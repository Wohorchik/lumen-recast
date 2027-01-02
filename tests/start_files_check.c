// What the start reads: lumen.ini (runtime/cfg.c) and playtime.txt (runtime/playtime.c) while another program holds
// them, long LUMEN_* variables, and the Mystery Gift switch (runtime/ov_gift.c) from lumen.ini. Needs no game files.
// Built and run by tests/host_files_check.py, one forked process per case. Linux opens a file whatever another program
// does with it, so the shims below refuse to read the file `held`.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../runtime/platform/platform.h"

static const char *held;   // the file (the end of its path) that cannot be read
static uint32_t held_ms;   // for this long
static uint32_t slept;
static void shim_sleep_ms(uint32_t ms) { slept += ms; }
static uint8_t *shim_read(const char *path, uint64_t *size) {
    size_t n = held ? strlen(held) : 0, k = strlen(path);
    if (n && k >= n && !strcmp(path + k - n, held) && slept < held_ms) return NULL;
    return plat_file_read(path, size);
}
#define plat_sleep_ms shim_sleep_ms
#define plat_file_read shim_read
static int double_click, box;   // a start without any output, and its message box
static int shim_double_click(void) { return double_click; }
static void shim_message(const char *title, const char *text) { (void)title, box += text && *text; }
#define plat_double_click shim_double_click
#define plat_message shim_message
#include "../runtime/cfg.c"
#include "../runtime/playtime.c"
#undef plat_sleep_ms
#undef plat_file_read
#undef plat_double_click
#undef plat_message
#include "../runtime/dispatch.h"
#include "../runtime/ov_gift.h"

// ---- the runtime around them
static char logged[8192];
void rt_log(const char *f, ...) {
    va_list a;
    va_start(a, f);
    size_t n = strlen(logged);
    vsnprintf(logged + n, sizeof logged - n, f, a);
    va_end(a);
}
const char *menu_text(UiTextId id) { return id == UI_MENU_INI_BUSY ? "busy" : ""; }
_Noreturn void rt_fatal(const char *f, ...) {
    va_list a;
    va_start(a, f);
    vprintf(f, a);
    va_end(a);
    _exit(3 + box);
}
const int rt_game_version = 202;
static RtConfig config = {.profile = "."};
const RtConfig *rt_config(void) { return &config; }
GfxStats gfx_stats(void) { return (GfxStats){0}; }
int gfx_window_focused(void) { return 1; }
static int wraps;
void rt_dispatch_wrap(uint64_t addr, GuestFn fn, GuestFn *orig) { (void)addr, (void)fn, (void)orig, wraps++; }
__attribute__((weak)) void gift_init(void);

static int bad;
#define CHECK(c, ...) \
    do { \
        int ok_ = (c); \
        bad += !ok_; \
        printf(ok_ ? "ok:   " : "FAIL: "), printf(__VA_ARGS__), putchar('\n'); \
    } while (0)
#define IS(a, b) ((a) && !strcmp((a), (b)))
static int says(const char *text) { return strstr(logged, text) != NULL; }

static void ini(const char *text) {   // lumen.ini next to this program, or none
    unlink("lumen.ini");
    if (text) plat_file_write("lumen.ini", text, strlen(text));
}
#define TOTAL "total_seconds 720000\n"
static int total_kept(void) {
    uint64_t n;
    uint8_t *b = plat_file_read("playtime.txt", &n);
    return b && n == strlen(TOTAL) && !memcmp(b, TOTAL, n);
}

static void ini_held_a_second(void) {
    ini("volume = 20\n");
    held = "lumen.ini", held_ms = 1000;
    cfg_init();
    CHECK(IS(cfg_get("TOTK_VOLUME"), "20"), "lumen.ini held for a second is read");
}
static void ini_held_for_good(void) {
    ini("volume = 20\n");
    held = "lumen.ini", held_ms = 1u << 30;
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) {
        cfg_init();
        _exit(0);
    }
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3, " <- lumen.ini held for good: no start with another save");
    fflush(stdout);
    if (!(pid = fork())) {
        double_click = 1;
        cfg_init();
        _exit(0);
    }
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 4, " <- the same after a double click: a message box says it");
}
static void ini_missing(void) {
    ini(NULL);
    cfg_init();
    CHECK(says("no settings file") && !slept, "no lumen.ini: %s", logged);
    ini("");
    logged[0] = 0;
    cfg_init();
    CHECK(says("no settings file") && !slept, "an empty lumen.ini: %s", logged);
}
static void long_variable(void) {
    static char value[3001];
    ini(NULL);
    for (int n = 511; n <= 3000; n += n < 512 ? 1 : 2488) {
        memset(value, 'm', sizeof value - 1);
        value[n] = 0;
        setenv("LUMEN_MODS_DISABLED", value, 1);
        unsetenv("TOTK_MODS_DISABLED");
        cfg_init();
        CHECK(IS(cfg_get("TOTK_MODS_DISABLED"), value), "a LUMEN_ variable of %d bytes", n);
    }
}
static void gift_on(void) {
    ini("mystery_gift = 1\ndevice_profile = deck\n");
    cfg_get("TOTK_TEX_HEAP_EXTRA_MB");   // mem_init reads it before cfg_init
    cfg_init();
    if (gift_init) gift_init();   // rt_boot
    CHECK(za_gift_on() && wraps == 1, "mystery_gift = 1 in lumen.ini: on %d, login hooks %d", za_gift_on(), wraps);
    CHECK(IS(cfg_device_profile(), "deck"), "device_profile = deck in lumen.ini: %s", cfg_device_profile());
}
static void gift_off(void) {
    ini(NULL);
    cfg_init();
    if (gift_init) gift_init();
    CHECK(!za_gift_on() && !wraps, "no mystery_gift: on %d, login hooks %d", za_gift_on(), wraps);
}
static void play(void) {   // a run that plays a second and exits
    uint64_t last = 0;
    plat_mutex_lock(&lock);
    load(config.profile);
    if (loaded == 1) tick_locked(1000, 1000, 1, &last);
    plat_mutex_unlock(&lock);
    playtime_save();
}
static void playtime_held_a_second(void) {
    plat_file_write("playtime.txt", TOTAL, strlen(TOTAL));
    held = "playtime.txt", held_ms = 1000;
    play();
    uint64_t total, session;
    CHECK(playtime_get(&total, &session) && total == 720001, "playtime.txt held for a second: total %llu",
          (unsigned long long)total);
}
static void playtime_held_for_good(void) {
    plat_file_write("playtime.txt", TOTAL, strlen(TOTAL));
    held = "playtime.txt", held_ms = 1u << 30;
    play();
    uint64_t total, session;
    int counted = playtime_get(&total, &session);
    CHECK(total_kept() && !counted && says("cannot read"), "playtime.txt held for good is left alone: %s", logged);
}
static void playtime_missing(void) {
    unlink("playtime.txt");
    play();
    uint64_t total, session;
    CHECK(playtime_get(&total, &session) && total == 1 && plat_file_size("playtime.txt") > 0 && !slept, "no playtime.txt yet");
    unlink("playtime.txt");
}

int main(void) {
    static void (*const cases[])(void) = {ini_held_a_second, ini_held_for_good, ini_missing, long_variable, gift_on, gift_off,
                                          playtime_held_a_second, playtime_held_for_good, playtime_missing};
    int fails = 0;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        fflush(stdout);
        pid_t pid = fork();
        if (!pid) {
            cases[i]();
            fflush(stdout);
            _exit(bad != 0);
        }
        int status;
        waitpid(pid, &status, 0);
        fails += status != 0;
    }
    unlink("lumen.ini");
    printf(fails ? "start_files_check: FAILED\n" : "start_files_check: passed\n");
    return fails != 0;
}
