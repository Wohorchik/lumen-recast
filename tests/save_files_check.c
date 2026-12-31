// Save data (runtime/fs_host.c) while another program holds a file of it, and with the process killed before every
// change it makes to the disk: the newest save is always loaded, every backup is whole. Needs no game files.
// Built and run by tests/host_files_check.py. Linux: each run of "the game" is a forked process. Windows keeps a file
// that another program opened from being deleted and its folder from being renamed; Linux does not, so the shims below
// refuse both for the file `held`.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../runtime/platform/platform.h"

enum { DIED = 201, FATAL = 202 };
static char held[1200];     // the file another program has open, "" for none
static int held_read;       // it cannot be read either (opened without sharing)
static uint64_t held_until; // plat_now_ms at which it is closed, 0 never
static int no_backups;      // save-backup refuses new entries (made by an elevated run)
static int no_space;        // no file can be made
static int kill_at, changes; // the process ends before its kill_at-th change to the disk
static uint64_t slept;

static uint64_t shim_now_ms(void) { return plat_now_ms() + slept; }
static int real_sleep; // --probe-save: its retry thread must not run through many tries at once
static void shim_sleep_ms(uint32_t ms) {
    if (real_sleep) plat_sleep_ms(ms);
    else __atomic_add_fetch(&slept, ms, __ATOMIC_RELAXED);
}
static int is_held(void) { return *held && (!held_until || shim_now_ms() < held_until); }
static int holds(const char *dir) {
    size_t n = strlen(dir);
    return is_held() && !strncmp(held, dir, n) && (held[n] == '/' || !held[n]);
}
static int in_backups(const char *p) { return no_backups && strstr(p, "/save-backup/") != NULL; }
static void change(void) {
    if (kill_at && __atomic_add_fetch(&changes, 1, __ATOMIC_RELAXED) == kill_at) _exit(DIED);
}
static int shim_rename(const char *from, const char *to, int durable) {
    (void)durable;
    change();
    return holds(from) || in_backups(to) ? PLAT_FS_BUSY : plat_fs_rename(from, to, 0);
}
static int shim_unlink(const char *p) { change(); return holds(p) ? PLAT_FS_BUSY : plat_fs_unlink(p); }
static int shim_rmdir(const char *p) { change(); return plat_fs_rmdir(p); }
static int shim_mkdir(const char *p) { change(); return in_backups(p) ? PLAT_FS_BUSY : plat_fs_mkdir(p); }
static int shim_link(const char *a, const char *b) { change(); return plat_fs_link(a, b); }
static PlatFile *shim_create(const char *p, int *err) { change(); return no_space ? NULL : plat_fs_create(p, err); }
static PlatFile *shim_open(const char *p, int write, int *err) {
    return held_read && holds(p) ? NULL : plat_fs_open(p, write, err);
}
static int64_t shim_pwrite(PlatFile *f, const void *b, uint32_t n, uint64_t at) {
    change();
    return plat_file_pwrite(f, b, n, at);
}
#define plat_now_ms shim_now_ms
#define plat_sleep_ms shim_sleep_ms
#define plat_fs_rename shim_rename
#define plat_fs_unlink shim_unlink
#define plat_fs_rmdir shim_rmdir
#define plat_fs_mkdir shim_mkdir
#define plat_fs_link shim_link
#define plat_fs_create shim_create
#define plat_fs_open shim_open
#define plat_file_pwrite shim_pwrite
#define plat_file_fsync(f) 1
#define plat_fs_sync_dir(p) ((void)(p))
#define LUMEN_PROBES
#include "../runtime/fs_host.c"

// ---- the runtime around fs_host.c, as far as it is used here
static int verbose;
static RtConfig config;
const RtGame rt_game = {.program_id = 5};
const RtConfig *rt_config(void) { return &config; }
void account_uid(uint64_t uid[2]) { uid[0] = 1, uid[1] = 2; }
int rt_knob(const char *name, const char *def) { (void)name; return atoi(def); }
uint64_t kern_now_ns(void) { return plat_now_ns(); }
int romfs_owns(const char *path) { (void)path; return 0; }
int romfs_handle(uint64_t h) { (void)h; return 0; }
void romfs_leave_out(void) {}
void fs_init(void) {}
void fs_trace(const char *what, const char *path) { (void)what, (void)path; }
void *mem_kernel_alloc(uint64_t size, uint64_t align) { (void)align; return calloc(1, size); }
void mem_kernel_free(void *p, uint64_t size) { (void)size; free(p); }
void mem_thaw(uint64_t addr, uint64_t size) { (void)addr, (void)size; }
extern const RtHostEntry __start_totk_ovr[], __stop_totk_ovr[];
static GuestFn registered[64];
static int nregistered;
static void nothing(Cpu *c) { (void)c; }   // the RomFS overrides, which are elsewhere
GuestFn hostfn_override(const char *name) {
    for (const RtHostEntry *e = __start_totk_ovr; e < __stop_totk_ovr; e++)
        if (!strcmp(e->name, name)) return e->fn;
    return nothing;
}
uint64_t hostfn_register(const char *name, GuestFn fn) { (void)name; registered[nregistered] = fn; return nregistered++; }
uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    va_list a;
    va_start(a, n);
    for (int i = 0; i < n; i++) c->x[i] = va_arg(a, uint64_t);
    va_end(a);
    registered[fn](c);
    return c->x[0];
}
void rt_log(const char *f, ...) {
    if (!verbose) return;
    va_list a;
    va_start(a, f);
    printf("  log: "), vprintf(f, a), putchar('\n');
    va_end(a);
}
_Noreturn void rt_fatal(const char *f, ...) {   // the message goes to fatal.txt for the checks
    va_list a;
    va_start(a, f);
    FILE *o = fopen("fatal.txt", "w");
    if (o) vfprintf(o, f, a), fclose(o);
    va_end(a);
    _exit(FATAL);
}

// ---- the checks
#undef CHECK
static int fails;
#define CHECK(c, ...) \
    do { \
        int ok_ = (c); \
        fails += !ok_; \
        if (!ok_ || verbose) printf(ok_ ? "ok:   " : "FAIL: "), printf(__VA_ARGS__), putchar('\n'); \
    } while (0)

#define P "save-files-check"
#define SAVE P "/save/00000000000000020000000000000001"
#define OLD P "/save-tx/old"
static uint64_t me[2] = {1, 2};

static void put(const char *path, int gen) {
    char text[16];
    uint64_t h;
    int32_t flush = 1;
    snprintf(text, sizeof text, "%3d", gen);
    create_file(path, 0);
    if (open_file(&h, path, FS_OPEN_WRITE | FS_OPEN_APPEND)) rt_fatal("open %s", path);
    write_file(h, 0, text, 3, &flush);
    close_file(h);
}

static int number_in(const char *dir, const char *name) {
    char *p = join(dir, name), text[16] = {0};
    FILE *f = fopen(p, "rb");
    if (f) fread(text, 1, 15, f), fclose(f);
    free(p);
    return f ? atoi(text) : -1;
}
// The generation of the save in dir: -1 nothing there, -2 a file is missing or of another generation.
static int gen_of(const char *dir) {
    if (plat_fs_kind(dir) != PLAT_FS_DIR) return -1;
    int g = number_in(dir, "main");
    return g > 0 && number_in(dir, "backup") == g && number_in(dir, "poke") == 1 ? g : -2;
}

static uint32_t *longest;   // ms the longest Commit of a run waited, shared with the child processes

// One run of the game: start, load, make the saves first to last. Exit code: the generation it loaded.
static void game(int first, int last) {
    config.profile = P;
    if (mount_save("save", me)) rt_fatal("mount");
    int loaded = gen_of(work_root);
    *longest = 0;
    for (int g = first; g <= last; g++) {
        put("save:/main", g), put("save:/backup", g);
        if (g == 1) put("save:/poke", 1);
        uint32_t before = __atomic_load_n(&slept, __ATOMIC_RELAXED);
        commit("save");
        save_wait_commit();
        uint32_t ms = __atomic_load_n(&slept, __ATOMIC_RELAXED) - before;
        if (ms > *longest) *longest = ms;
    }
    unmount("save");
    fflush(stdout);
    _exit(loaded < 0 ? 200 : loaded);
}
static int run(int first, int last) {
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) game(first, last);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void hold(const char *file, int unreadable) {
    snprintf(held, sizeof held, "%s", file);
    held_read = unreadable, held_until = 0;
}

static int names_in(const char *dir, const char *prefix, char out[][64]) {
    Listing l;
    list_dir(dir, &l);
    int n = 0;
    for (int i = 0; i < l.n; i++)
        if (!strncmp(l.e[i].name, prefix, strlen(prefix)) && n < 64) snprintf(out[n++], 64, "%s", l.e[i].name);
    listing_free(l.e, l.n);
    qsort(out, (size_t)n, 64, name_cmp);
    return n;
}
// The newest three backups' generations, oldest first, as "2 3 4"; a damaged one shows as -2. A process killed while it
// deleted a fourth leaves the rest of that one, the oldest, for the next Commit to delete.
static const char *backups(void) {
    static char text[256];
    char names[64][64];
    int n = names_in(P "/save-backup", "", names), at = 0;
    *text = 0;
    for (int i = n > 3 ? n - 3 : 0; i < n; i++) {
        char *p = join(P "/save-backup", names[i]);
        at += snprintf(text + at, sizeof text - (size_t)at, at ? " %d" : "%d", gen_of(p));
        free(p);
    }
    return text;
}
static int pending(void) {   // the generation waiting in save-tx/ready-<n>
    char names[64][64];
    int n = names_in(P "/save-tx", "ready-", names);
    if (!n) return -1;
    char *p = join(P "/save-tx", names[n - 1]);
    int g = gen_of(p);
    free(p);
    return g;
}
static int leftovers(void) {
    char names[64][64];
    return names_in(P "/save-tx", "", names);
}
static void fatal_text(char *out, size_t n) {
    FILE *f = fopen("fatal.txt", "r");
    size_t got = f ? fread(out, 1, n - 1, f) : 0;
    out[got] = 0;
    if (f) fclose(f);
}

// A profile with save 4, its three backups; then, with save-tx/old held, save 5: old (4) cannot go to save-backup.
static void held_old(void) {
    *held = 0;
    remove_tree(P);
    run(1, 4);
    hold(OLD "/poke", 0);
    run(5, 5);
}

static void check_held_old(void) {
    held_old();
    CHECK(gen_of(SAVE) == 5 && gen_of(OLD) == 4 && !strcmp(backups(), "1 2 3"),
          "the replaced save is held: save %d, old %d, backups %s", gen_of(SAVE), gen_of(OLD), backups());
    int loaded = run(6, 6);
    CHECK(loaded == 5 && pending() == 6 && gen_of(SAVE) == 5 && gen_of(OLD) == 4 && !strcmp(backups(), "1 2 3"),
          "the next run and Commit: loaded %d, waits %d, save %d, old %d, backups %s", loaded, pending(), gen_of(SAVE),
          gen_of(OLD), backups());
    CHECK(*longest <= 500, "a Commit with old held waited %u ms", *longest);
    loaded = run(7, 8);
    CHECK(loaded == 6 && pending() == 8 && gen_of(OLD) == 4, "the run after it: loaded %d, waits %d, old %d", loaded,
          pending(), gen_of(OLD));
    *held = 0;
    loaded = run(0, -1);
    CHECK(loaded == 8 && gen_of(SAVE) == 8 && !leftovers() && !strcmp(backups(), "3 4 5"),
          "the file is closed: loaded %d, save %d, %d left in save-tx, backups %s", loaded, gen_of(SAVE), leftovers(),
          backups());

    // save-backup itself refuses new folders: saves still reach save/<uid>, without backups
    held_old();
    *held = 0, no_backups = 1;
    run(6, 7);
    no_backups = 0;
    CHECK(gen_of(SAVE) == 7 && pending() < 0 && !strcmp(backups(), "1 2 3"), "no new backups: save %d, waits %d, backups %s",
          gen_of(SAVE), pending(), backups());
}

// The process dies before every change to the disk in turn, the next start dies too, then one runs through; with old
// held all the time or released before the first of them.
static void check_crashes(int stays_held, int waits) {
    int n = 1, old = 0, new = 0;
    for (int bad = 0; n < 400 && !bad; n++) {
        held_old();
        int before = 5, before_fails = fails;
        if (waits) run(6, 6), before = 6;   // a finished commit waits in ready
        if (!stays_held) *held = 0;
        kill_at = n;
        int r = run(9, 9);
        int done = r != DIED;
        kill_at = 1 + n * 7 % 40;
        run(0, -1);
        kill_at = 0;
        int loaded = run(0, -1);
        CHECK(done ? loaded == 9 : loaded == before || loaded == 9, "killed at change %d: loaded %d", n, loaded);
        CHECK(!stays_held || gen_of(OLD) == 4, "killed at change %d: old %d", n, gen_of(OLD));
        *held = 0;
        int last = run(0, -1);
        CHECK(last == loaded && gen_of(SAVE) == loaded && !leftovers(), "killed at change %d, released: loaded %d, was %d, "
              "save %d, %d left in save-tx", n, last, loaded, gen_of(SAVE), leftovers());
        const char *want = !waits && loaded == 5 ? "2 3 4" : stays_held || !waits ? "3 4 5" : loaded == 6 ? "3 4 5" : NULL;
        const char *got = backups();
        // a ready commit swapped in before the next save is a backup of its own
        CHECK(want ? !strcmp(got, want) : !strcmp(got, "4 5 6") || !strcmp(got, "3 4 5"), "killed at change %d: backups %s", n,
              got);
        bad = fails != before_fails;
        loaded == before ? old++ : new++;
        if (done) break;
    }
    CHECK(n > 20 && n < 400 && old && new, "%d kills covered both outcomes (%d, %d)", n, old, new);
    printf("killed at each of %d changes to the disk (old held %s, a commit waiting %s): the save before %d times, the new "
           "one %d times\n", n, stays_held ? "throughout" : "before", waits ? "yes" : "no", old, new);
}

static void check_held_save(void) {
    *held = 0;
    remove_tree(P);
    run(1, 4);
    hold(SAVE "/main", 1);
    held_until = shim_now_ms() + 1000;
    int loaded = run(5, 5);
    CHECK(loaded == 4 && gen_of(SAVE) == 5, "a save file held for a second at start: loaded %d, save %d", loaded,
          gen_of(SAVE));
    char why[1024];
    hold(SAVE "/main", 1);
    loaded = run(0, -1);
    fatal_text(why, sizeof why);
    CHECK(loaded == FATAL && strstr(why, "/main") && !strstr(why, "administrator"), "held for good: exit %d, %s", loaded, why);
    *held = 0;
    no_space = 1;
    loaded = run(0, -1);
    no_space = 0;
    fatal_text(why, sizeof why);
    CHECK(loaded == FATAL && strstr(why, "administrator"), "the working copy cannot be written: exit %d, %s", loaded, why);
    loaded = run(0, -1);
    CHECK(loaded == 5 && !strcmp(backups(), "2 3 4"), "the start after them: loaded %d, backups %s", loaded, backups());
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    longest = mmap(NULL, sizeof *longest, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) real_sleep = 1, exit(probe_save());   // lumen.exe --probe-save
    int status;
    waitpid(pid, &status, 0);
    CHECK(!status, "--probe-save");
    check_held_save();
    check_held_old();
    for (int i = 0; i < 4; i++) check_crashes(i & 1, i >> 1);
    *held = 0;
    remove_tree(P);
    unlink("fatal.txt");
    printf(fails ? "save_files_check: FAILED\n" : "save_files_check: passed\n");
    return fails != 0;
}
