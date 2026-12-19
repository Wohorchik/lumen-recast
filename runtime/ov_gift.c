// Mystery Gift without Nintendo's servers (Link Play > Mystery Gift: "Get with Code/Password", "Check Mystery Gifts").
// The approach is the one of Hexveil404/PokeZ-ARecomp (MIT; PR 287, commit 9746734, runtime/services/bcat.c,
// runtime/hle/mystery_gift.c and the nifm/account answers of services/misc.c and acc.c): the game goes online as a
// console would, its delivery cache (bcat) is served from a folder, the login to the game's own servers is put in the
// state "already logged in", and the network clock is the PC's. This port answers at the nn:: call level
// (HOST_OVERRIDE), where that one answers the IPC services below it, so the code is written for these overrides; the
// design follows theirs closely, though: the folder layout with its _default fallback, logging every name the game
// asks for, the result codes, and the findings of the 0x2C8-byte card format, the BCAT directory name "normal" and
// the login request's state byte (+0x50: 2 is done). Credit: Hexveil404/PokeZ-ARecomp, MIT (THIRD_PARTY_NOTICES.md).
//
// mystery_gift = 1 in lumen.ini (TOTK_MYSTERY_GIFT) or ZA_MYSTERY_GIFT=1 switches it on. Default off: ov_offline.c and
// ov_system.c then answer as an offline console.
//
// Delivery cache: <profile>/mystery_gift/bcat/<directory>/<file>, read as it is. A file is the cards one after another,
// 0x2C8 bytes each (a WA9, the parser of the game refuses any other size). A directory or file the game asks for that is
// not there is looked for in mystery_gift/bcat/_default/ (a file: the same name, else _default/_default), for the case
// that the names the game uses are not known yet; the log says which was served. Every directory and file the game
// asks for is logged ("gift:") found or not. tools/za_gifts.py fills the folder from Project Pokemon's EventsGallery
// (or from a folder of .wa9 files); nothing of any game is shipped here.
//
// ZA_GIFT_TRACE=1 (ov_offline.c) additionally logs every account/nifm/bcat gate the flow reaches.
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cfg.h"
#include "dispatch.h"
#include "host.h"
#include "ov_gift.h"
#include "platform/platform.h"

extern const int rt_game_version;

#define R_BCAT_NOT_FOUND RT_RESULT(122, 2)       // nn::bcat ResultNotFound
#define R_BCAT_NOT_OPEN RT_RESULT(122, 6)        // (guess) used before Open
#define R_BCAT_INVALID RT_RESULT(122, 1)         // (guess) bad name
#define R_FAIL_SSL RT_RESULT(123, 1)             // (guess) no TLS stack on the host: the game's own code reports no connection
#define NAME_LEN 0x20
#define MAX_ENTRIES 100

int za_gift_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("ZA_MYSTERY_GIFT");   // the older switch, kept
        if (!e || !*e) e = cfg_get("TOTK_MYSTERY_GIFT");
        on = e && *e && *e != '0';
    }
    return on;
}

static char g_root[1100];
static PlatMutex g_lock = PLAT_MUTEX_INIT;
static const char *root(void) { return g_root; }   // set by root_init at the first bcat call, read-only after
static void root_init(void) {
    plat_mutex_lock(&g_lock);
    if (!g_root[0]) snprintf(g_root, sizeof g_root, "%s/mystery_gift/bcat", rt_config()->profile);
    plat_mutex_unlock(&g_lock);
}

// A name from the game: printable, no path separators or "..", at most 0x1F characters.
static int name_ok(const char *s, size_t max) {
    size_t n = strnlen(s, max);
    if (!n || n >= max) return 0;
    if (s[0] == '.' || s[n - 1] == '.' || s[n - 1] == ' ') return 0;   // ".", "..", and names Windows would rewrite
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7e || s[i] == '/' || s[i] == '\\' || s[i] == ':') return 0;
    return 1;
}
static int is_dir(const char *path) {
    struct stat st;
    return !stat(path, &st) && S_ISDIR(st.st_mode);
}

// ---- host state of the SDK's file and directory objects, by the object's address. The objects belong to the SDK (their
// layout is not used here); Close and the next Open reset the entry, and an object destroyed without Close leaves one
// that its address's next owner overwrites.
typedef struct { uint64_t obj; FILE *f; int64_t size; char dir[NAME_LEN + 1], file[NAME_LEN + 1]; } GFile;
typedef struct { uint64_t obj; int open; char path[1200], dir[NAME_LEN + 1]; } GDir;
#define MAX_OBJ 32
static GFile g_files[MAX_OBJ];
static GDir g_dirs[MAX_OBJ];

static GFile *file_of(uint64_t obj, int create) {
    GFile *free_slot = NULL;
    for (int i = 0; i < MAX_OBJ; i++) {
        if (g_files[i].obj == obj) return &g_files[i];
        if (!g_files[i].obj && !free_slot) free_slot = &g_files[i];
    }
    if (create && free_slot) { memset(free_slot, 0, sizeof *free_slot); free_slot->obj = obj; return free_slot; }
    return NULL;
}
static GDir *dir_of(uint64_t obj, int create) {
    GDir *free_slot = NULL;
    for (int i = 0; i < MAX_OBJ; i++) {
        if (g_dirs[i].obj == obj) return &g_dirs[i];
        if (!g_dirs[i].obj && !free_slot) free_slot = &g_dirs[i];
    }
    if (create && free_slot) { memset(free_slot, 0, sizeof *free_slot); free_slot->obj = obj; return free_slot; }
    return NULL;
}
static void file_reset(GFile *g) {
    if (g->f) fclose(g->f);
    g->f = NULL;
    g->size = 0;
}

// ---- enumeration
static int list_files(const char *path, char names[][NAME_LEN + 1], int64_t *sizes, int max) {
    DIR *d = opendir(path);
    int n = 0;
    for (struct dirent *e; d && n < max && (e = readdir(d));) {
        if (e->d_name[0] == '.' || strlen(e->d_name) >= NAME_LEN) continue;
        char full[1400];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", path, e->d_name);
        if (stat(full, &st) || !S_ISREG(st.st_mode)) continue;
        int i = n++;   // sorted by name, so the order does not depend on the host's
        while (i > 0 && strcmp(names[i - 1], e->d_name) > 0) {
            memcpy(names[i], names[i - 1], NAME_LEN + 1);
            if (sizes) sizes[i] = sizes[i - 1];
            i--;
        }
        snprintf(names[i], NAME_LEN + 1, "%s", e->d_name);
        if (sizes) sizes[i] = (int64_t)st.st_size;
    }
    if (d) closedir(d);
    return n;
}

// Result EnumerateDeliveryCacheDirectory(int *outCount, DirectoryName *out, int capacity)
void gift_bcat_enum(Cpu *c) {
    int32_t *n = arg_p(c, 0);
    uint8_t *out = arg_p(c, 1);
    int cap = (int32_t)arg_x(c, 2), count = 0;
    if (cap < 0) cap = 0;
    root_init();
    DIR *d = opendir(root());
    for (struct dirent *e; d && out && count < cap && count < MAX_ENTRIES && (e = readdir(d));) {
        char path[1400];
        if (e->d_name[0] == '.' || e->d_name[0] == '_' || strlen(e->d_name) >= NAME_LEN) continue;
        snprintf(path, sizeof path, "%s/%s", root(), e->d_name);
        if (!is_dir(path)) continue;
        memset(out + (size_t)count * NAME_LEN, 0, NAME_LEN);
        memcpy(out + (size_t)count * NAME_LEN, e->d_name, strlen(e->d_name));
        rt_log("gift: bcat directory %s", e->d_name);
        count++;
    }
    if (d) closedir(d);
    rt_log("gift: bcat enumerate: %d director%s (%s)", count, count == 1 ? "y" : "ies", root());
    if (n) *n = count;
    ret_x(c, 0);
}

// Result RequestSyncDeliveryCache(DeliveryCacheProgress *p): there is nothing to download, so the progress reads done
// at once. The object (sdk DeliveryCacheProgress): +0x20 the IPC service (left null: Update does nothing), +0x58 the
// 0x200-byte DeliveryCacheProgressImpl, whose first word is the status (9 is Done) and the second the Result. The
// game's inline reads and the SDK's getters (status read at +0x58) take them from there.
void gift_bcat_sync(Cpu *c) {
    uint8_t *p = arg_p(c, 0);
    if (!p) rt_fatal("nn::bcat::RequestSyncDeliveryCache: null progress");
    root_init();
    memset(p + 0x58, 0, 0x200);
    *(int32_t *)(p + 0x58) = 9;
    rt_log("gift: bcat sync request: served from %s", root());
    ret_x(c, 0);
}

// ---- directories
static void dir_open(Cpu *c, const char *name) {
    uint64_t obj = arg_x(c, 0);
    root_init();
    if (!name_ok(name, NAME_LEN + 1)) { rt_log("gift: bcat directory open: bad name"); ret_x(c, R_BCAT_INVALID); return; }
    plat_mutex_lock(&g_lock);
    GDir *d = dir_of(obj, 1);
    if (!d) { plat_mutex_unlock(&g_lock); rt_log("gift: bcat: too many open directories"); ret_x(c, R_BCAT_INVALID); return; }
    snprintf(d->dir, sizeof d->dir, "%s", name);
    snprintf(d->path, sizeof d->path, "%s/%s", root(), name);
    d->open = is_dir(d->path);
    const char *via = "";
    char def[1200];
    snprintf(def, sizeof def, "%s/_default", root());
    if (!d->open && is_dir(def)) { snprintf(d->path, sizeof d->path, "%s", def); d->open = 1; via = " (served from _default)"; }
    rt_log("gift: bcat directory open %s: %s%s", name, d->open ? "found" : "missing", via);
    int ok = d->open;
    if (!ok) d->obj = 0;
    plat_mutex_unlock(&g_lock);
    ret_x(c, ok ? 0 : R_BCAT_NOT_FOUND);
}
void gift_bcat_dir_open_name(Cpu *c) {   // the DirectoryName is a 0x20-byte NUL-padded name
    char name[NAME_LEN + 1];
    const char *raw = arg_p(c, 1);
    if (!raw) { ret_x(c, R_BCAT_INVALID); return; }
    memcpy(name, raw, NAME_LEN);
    name[NAME_LEN] = 0;
    dir_open(c, name);
}
void gift_bcat_dir_open_str(Cpu *c) {
    const char *name = arg_p(c, 1);
    if (!name) { ret_x(c, R_BCAT_INVALID); return; }
    char buf[NAME_LEN + 1];
    snprintf(buf, sizeof buf, "%.*s", NAME_LEN, name);
    dir_open(c, buf);
}
// Result Read(int *outCount, DeliveryCacheDirectoryEntry *out, int capacity); an entry (0x38): name[0x20], s64 size, digest[0x10]
void gift_bcat_dir_read(Cpu *c) {
    int32_t *n = arg_p(c, 1);
    uint8_t *out = arg_p(c, 2);
    int cap = (int32_t)arg_x(c, 3);
    if (cap < 0) cap = 0;
    plat_mutex_lock(&g_lock);
    GDir *d = dir_of(arg_x(c, 0), 0);
    if (!d || !d->open) { plat_mutex_unlock(&g_lock); ret_x(c, R_BCAT_NOT_OPEN); return; }
    char names[MAX_ENTRIES][NAME_LEN + 1];
    int64_t sizes[MAX_ENTRIES];
    int count = list_files(d->path, names, sizes, MAX_ENTRIES);
    if (count > cap) count = cap;
    for (int i = 0; out && i < count; i++) {
        uint8_t *e = out + (size_t)i * 0x38;
        memset(e, 0, 0x38);
        memcpy(e, names[i], strlen(names[i]));
        memcpy(e + 0x20, &sizes[i], 8);
    }
    rt_log("gift: bcat directory read %s: %d file(s)", d->dir, count);
    plat_mutex_unlock(&g_lock);
    if (n) *n = count;
    ret_x(c, 0);
}
void gift_bcat_dir_close(Cpu *c) {
    plat_mutex_lock(&g_lock);
    GDir *d = dir_of(arg_x(c, 0), 0);
    if (d) d->obj = 0;
    plat_mutex_unlock(&g_lock);
}

// ---- files
// Result Open(const char *path): "<directory>/<file>" (the SDK splits it at the first '/'; "<directory>:/<file>" is
// accepted too)
void gift_bcat_file_open(Cpu *c) {
    const char *path = arg_p(c, 1);
    char dir[NAME_LEN + 1] = {0}, file[NAME_LEN + 1] = {0};
    const char *sep = path ? strchr(path, '/') : NULL;
    size_t dl = sep ? (size_t)(sep - path) : 0;
    const char *fn = sep ? sep + 1 : NULL;
    if (dl && path[dl - 1] == ':') dl--;
    root_init();
    if (!sep || dl >= NAME_LEN || strlen(fn) >= NAME_LEN) {
        rt_log("gift: bcat file open: bad path \"%.60s\"", path ? path : "(null)");
        ret_x(c, R_BCAT_INVALID);
        return;
    }
    memcpy(dir, path, dl);
    snprintf(file, sizeof file, "%s", fn);
    if (!name_ok(dir, NAME_LEN + 1) || !name_ok(file, NAME_LEN + 1)) { rt_log("gift: bcat file open: bad name in \"%.60s\"", path); ret_x(c, R_BCAT_INVALID); return; }
    plat_mutex_lock(&g_lock);
    GFile *g = file_of(arg_x(c, 0), 1);
    if (!g) { plat_mutex_unlock(&g_lock); rt_log("gift: bcat: too many open files"); ret_x(c, R_BCAT_INVALID); return; }
    file_reset(g);
    snprintf(g->dir, sizeof g->dir, "%s", dir);
    snprintf(g->file, sizeof g->file, "%s", file);
    char p[1400];
    const char *via = "";
    snprintf(p, sizeof p, "%s/%s/%s", root(), dir, file);
    g->f = fopen(p, "rb");
    if (!g->f) {
        snprintf(p, sizeof p, "%s/_default/%s", root(), file);
        if ((g->f = fopen(p, "rb"))) via = " via _default/";
    }
    if (!g->f) {
        snprintf(p, sizeof p, "%s/_default/_default", root());
        if ((g->f = fopen(p, "rb"))) via = " via _default/_default";
    }
    if (g->f) {
        plat_fseek64(g->f, 0, SEEK_END);
        g->size = plat_ftell64(g->f);
        plat_fseek64(g->f, 0, SEEK_SET);
    }
    rt_log("gift: bcat file open %s/%s: %s%s (%lld bytes)", dir, file, g->f ? "found" : "missing", via, (long long)g->size);
    int ok = g->f != NULL;
    if (!ok) g->obj = 0;
    plat_mutex_unlock(&g_lock);
    ret_x(c, ok ? 0 : R_BCAT_NOT_FOUND);
}
// Result Read(size_t *outRead, int64_t offset, void *buffer, size_t size)
void gift_bcat_file_read(Cpu *c) {
    uint64_t *out = arg_p(c, 1);
    int64_t off = (int64_t)arg_x(c, 2);
    void *buf = arg_p(c, 3);
    uint64_t size = arg_x(c, 4), n = 0;
    plat_mutex_lock(&g_lock);
    GFile *g = file_of(arg_x(c, 0), 0);
    if (!g || !g->f) { plat_mutex_unlock(&g_lock); ret_x(c, R_BCAT_NOT_OPEN); return; }
    if (buf && off >= 0 && off < g->size) {
        uint64_t want = (uint64_t)(g->size - off);
        if (want > size) want = size;
        plat_fseek64(g->f, off, SEEK_SET);
        n = fread(buf, 1, (size_t)want, g->f);
    }
    plat_mutex_unlock(&g_lock);
    if (out) *out = n;
    ret_x(c, 0);
}
// int64_t GetSize()
void gift_bcat_file_size(Cpu *c) {
    plat_mutex_lock(&g_lock);
    GFile *g = file_of(arg_x(c, 0), 0);
    int64_t s = g && g->f ? g->size : 0;
    plat_mutex_unlock(&g_lock);
    ret_x(c, (uint64_t)s);
}
void gift_bcat_file_close(Cpu *c);
// D1 of the SDK's file and directory objects: an object destroyed without Close must not keep its FILE* or its slot.
static void bcat_file_dtor(Cpu *c) { gift_bcat_file_close(c); }
static void bcat_dir_dtor(Cpu *c) { gift_bcat_dir_close(c); }
void gift_bcat_file_close(Cpu *c) {
    plat_mutex_lock(&g_lock);
    GFile *g = file_of(arg_x(c, 0), 0);
    if (g) { file_reset(g); g->obj = 0; }
    plat_mutex_unlock(&g_lock);
}

// ---- account / nifm, "online"
static const char k_token[] = "mystery-gift-offline";   // placeholder: only the game's own servers would check it

void gift_nsa_get_id(Cpu *c) {
    uint64_t *id = arg_p(c, 0);
    if (id) *id = 0x0123456789abcdefull;   // a Network Service Account id that is not zero
    ret_x(c, 0);
}
void gift_nsa_token_cache(Cpu *c) {
    uint64_t *size = arg_p(c, 0);
    char *buf = arg_p(c, 1);
    uint64_t cap = arg_x(c, 2), n = sizeof k_token - 1;
    if (buf && cap) {
        if (n > cap) n = cap;
        memcpy(buf, k_token, n);
    } else {
        n = 0;
    }
    if (size) *size = n;
    ret_x(c, 0);
}

// An account context (nn::account::AsyncContext: its first field is the pointer to the IPC context). No real context
// exists on this host, so the pointer is a sentinel and the context's methods are answered here: done, success, with
// an event that is signalled.
// The object is +0 vtable, +8 Uid, +0x18 the IAsyncContext pointer (every method of the SDK loads it from there): only
// +0x18 is written, and the methods that read it are all overridden here.
static uint64_t g_ctx_sentinel;
void gift_nsa_async(Cpu *c) {
    uint8_t *ctx = arg_p(c, 0);
    plat_mutex_lock(&g_lock);
    if (!g_ctx_sentinel) g_ctx_sentinel = (uint64_t)(uintptr_t)mem_kernel_alloc(0x40, 16);
    plat_mutex_unlock(&g_lock);
    if (ctx) *(uint64_t *)(ctx + 0x18) = g_ctx_sentinel;
    ret_x(c, 0);
}
static void ctx_get_event(Cpu *c) {   // Result AsyncContext::GetSystemEvent(os::SystemEvent *): signalled, manual clear
    uint64_t ev = arg_x(c, 1);
    if (!ev) { ret_x(c, R_BCAT_INVALID); return; }
    kern_bind_system_event(c, ev, 0);
    kern_signal_system_event(ev);
    ret_x(c, 0);
}
static void ctx_cancel(Cpu *c) { ret_x(c, 0); }
static void ctx_has_done(Cpu *c) {   // Result HasDone(bool *)
    uint8_t *out = arg_p(c, 1);
    if (out) *out = 1;
    ret_x(c, 0);
}
static void ctx_result(Cpu *c) { ret_x(c, 0); }
static void ctx_dtor(Cpu *c) {   // the sentinel owns nothing: no release call through it
    uint8_t *p = arg_p(c, 0);
    if (p) *(uint64_t *)(p + 0x18) = 0;
}
static void ctx_license_kind(Cpu *c) { ret_x(c, 1); }   // NetworkServiceLicenseKind: Common

void gift_ip_config(Cpu *c) {   // GetCurrentIpConfigInfo(in_addr *ip, *mask, *gateway, *dns1, *dns2)
    static const uint32_t v[5] = {0x0100007f, 0x000000ff, 0x0100007f, 0x0100007f, 0x0100007f};   // 127.0.0.1 /8
    for (int i = 0; i < 5; i++) {
        uint32_t *o = arg_p(c, i);
        if (o) *o = v[i];
    }
    ret_x(c, 0);
}

// ---- nn::ssl and nn::socket: nothing on this host speaks TLS or reaches a network. Both would open IPC services the
// host has none of, so the first call answers a clean failure and the game's own code reports "couldn't connect".
static void ov_fail_ssl(Cpu *c) { ret_x(c, R_FAIL_SSL); }
static void ov_void(Cpu *c) { (void)c; }
static void ov_ssl_finalize(Cpu *c) { ret_x(c, 0); }   // Result Finalize()
static void ov_sock_init(Cpu *c) { ret_x(c, za_gift_on() ? 0 : RT_RESULT(125, 1)); }   // Result Initialize(const Config &)
static void ov_sock_fail(Cpu *c) { ret_x(c, (uint64_t)-1); }                           // int/ssize_t -1
static void ov_sock_errno(Cpu *c) { ret_x(c, 50); }                                    // ENETDOWN (Horizon errno 50)
static void ov_sock_gai(Cpu *c) {   // GetAddrInfo(node, service, hints, res **): no resolver
    void **res = arg_p(c, 3);
    if (res) *res = NULL;
    ret_x(c, 8);   // EAI_NONAME
}

// ---- the game servers' login (generator-free hook on a lifted function by address, version 2.0.2)
// The online flow runs requests step by step: the network environment, the login to the game servers (the request's
// update at main+0x191f284: state at +0x50: 0 start, 1 running, 2 done, 3 failed) and then the gift download. Nothing here
// can log in, so the login's state is set to done before its first update; the game's own code then marks it complete
// and goes on to the BCAT step. Nothing else of the game's is changed.
static GuestFn g_login_orig;
static void gift_login_update(Cpu *c) {
    uint32_t *state = (uint32_t *)(uintptr_t)(c->x[0] + 0x50);
    static int logged;
    if (*state != 2) {
        if (!__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED)) rt_log("gift: game-server login skipped (state %u -> 2, done)", *state);
        *state = 2;
    }
    g_login_orig(c);
}
__attribute__((constructor)) static void gift_register(void) {   // before hostfn_seal builds the dispatch table
    if (za_gift_on() && rt_game_version == 202) rt_dispatch_wrap(0x700191f284ull, gift_login_update, &g_login_orig);
}

HOST_OVERRIDE("_ZN2nn3ssl10InitializeEv", ov_fail_ssl);
HOST_OVERRIDE("_ZN2nn3ssl8FinalizeEv", ov_ssl_finalize);
HOST_OVERRIDE("_ZN2nn3ssl7Context6CreateENS1_10SslVersionE", ov_fail_ssl);
HOST_OVERRIDE("_ZN2nn3ssl7Context7DestroyEv", ov_fail_ssl);
HOST_OVERRIDE("_ZN2nn3ssl7Context15ImportClientPkiEPmPKcS4_jj", ov_fail_ssl);
HOST_OVERRIDE("_ZN2nn3ssl7Context15ImportServerPkiEPmPKcjNS0_17CertificateFormatE", ov_fail_ssl);
HOST_OVERRIDE("_ZN2nn3ssl7Context9ImportCrlEPmPKcj", ov_fail_ssl);
HOST_OVERRIDE("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj", ov_fail_ssl);
HOST_OVERRIDE("_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", ov_fail_ssl);
HOST_OVERRIDE("_ZN2nn6socket10InitializeERKNS0_6ConfigE", ov_sock_init);
HOST_OVERRIDE("_ZN2nn6socket6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket6SocketEiii", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket11EventFdReadEiPm", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket12EventFdWriteEim", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket4BindEiPK8sockaddrj", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket4BindEiPKNS0_8SockAddrEj", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket4PollEP6pollfdmi", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket5CloseEi", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket6SendToEiPKvmNS0_7MsgFlagEPKNS0_8SockAddrEj", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket8ShutdownEii", ov_sock_fail);
HOST_OVERRIDE("_ZN2nn6socket12GetLastErrnoEv", ov_sock_errno);
HOST_OVERRIDE("_ZN2nn6socket12GetLastErrorEv", ov_sock_errno);
HOST_OVERRIDE("_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_", ov_sock_gai);
HOST_OVERRIDE("_ZN2nn6socket11GetAddrInfoEPKcS2_PKNS0_8AddrInfoEPPS3_", ov_sock_gai);
HOST_OVERRIDE("_ZN2nn6socket12FreeAddrInfoEP8addrinfo", ov_void);
HOST_OVERRIDE("_ZN2nn6socket12FreeAddrInfoEPNS0_8AddrInfoE", ov_void);
HOST_OVERRIDE("_ZN2nn7account12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", ctx_get_event);
HOST_OVERRIDE("_ZN2nn7account12AsyncContext6CancelEv", ctx_cancel);
HOST_OVERRIDE("_ZN2nn7account12AsyncContext7HasDoneEPb", ctx_has_done);
HOST_OVERRIDE("_ZN2nn7account12AsyncContext9GetResultEv", ctx_result);
HOST_OVERRIDE("_ZNK2nn7account12AsyncContext7HasDoneEPb", ctx_has_done);
HOST_OVERRIDE("_ZNK2nn7account12AsyncContext9GetResultEv", ctx_result);
HOST_OVERRIDE("_ZN2nn4bcat17DeliveryCacheFileD1Ev", bcat_file_dtor);
HOST_OVERRIDE("_ZN2nn4bcat22DeliveryCacheDirectoryD1Ev", bcat_dir_dtor);
HOST_OVERRIDE("_ZN2nn7account12AsyncContextD1Ev", ctx_dtor);
HOST_OVERRIDE("_ZN2nn7account12AsyncContextD2Ev", ctx_dtor);
HOST_OVERRIDE("_ZN2nn7account37AsyncNetworkServiceLicenseInfoContext28GetNetworkServiceLicenseKindEv", ctx_license_kind);
