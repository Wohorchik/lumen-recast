// Opening a mod's file during play (runtime/romfs.c romfs_open) while another program holds it. Needs no game files.
// Built and run by tests/host_files_check.py. On Linux nothing refuses the open, so a shim does; the Windows build
// holds the file with real handles and also checks what plat_file_open and plat_file_read share.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/platform/platform.h"

static uint32_t slept, held_ms;
#ifdef _WIN32
#include <windows.h>
static HANDLE holder = INVALID_HANDLE_VALUE;
static void hold(uint32_t ms) {
    holder = CreateFileA("mod.bin", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    held_ms = ms;
}
static void shim_sleep_ms(uint32_t ms) {
    slept += ms;
    if (slept >= held_ms && holder != INVALID_HANDLE_VALUE) CloseHandle(holder), holder = INVALID_HANDLE_VALUE;
}
#define shim_open plat_file_open
#else
static void hold(uint32_t ms) { held_ms = ms; }
static void shim_sleep_ms(uint32_t ms) { slept += ms; }
static PlatFile *shim_open(const char *path) { return slept < held_ms ? NULL : plat_file_open(path); }
#define plat_file_open shim_open
#endif
#define plat_sleep_ms shim_sleep_ms
#include "../runtime/romfs.c"

uint32_t rt_trace;
void mem_thaw(uint64_t addr, uint64_t size) { (void)addr, (void)size; }
uint64_t kern_now_ns(void) { return plat_now_ns(); }
void perf_load_romfs(uint64_t start, uint64_t bytes) { (void)start, (void)bytes; }
void rt_log(const char *f, ...) { (void)f; }

static int fails;
#define CHECK(c, ...) \
    do { \
        int ok_ = (c); \
        fails += !ok_; \
        printf(ok_ ? "ok:   " : "FAIL: "), printf(__VA_ARGS__), putchar('\n'); \
    } while (0)
static int result(void) {
    remove("mod.bin");
    printf(fails ? "overlay_open_check: FAILED\n" : "overlay_open_check: passed\n");
    fflush(stdout);
    return fails != 0;
}
static const char *expect_fatal;   // part of the message of the fatal that ends the run well
_Noreturn void rt_fatal(const char *f, ...) {
    char text[1024];
    va_list a;
    va_start(a, f);
    vsnprintf(text, sizeof text, f, a);
    va_end(a);
    CHECK(expect_fatal && strstr(text, expect_fatal), "fatal: %s", text);
    exit(result());
}

int main(void) {
    static struct { char head[24]; Entry e; char name[8]; } index = {.e = {0, 1, 0, 6}, .name = "a.bin"};
    index_bytes = (uint8_t *)&index;
    index_size = sizeof index, file_count = 1, strings_offset = 48;
    romfs_leave_out();
    plat_file_write("mod.bin", "mod", 3);
    PlatFile *f = plat_file_open("mod.bin");
    static Overlay o = {.index = 0, .size = 3, .path = "mod.bin", .name = "a.bin"};
    o.id = identity_of(f);
    plat_file_close(f);
    overlays = &o, noverlay = 1;
    romfs_mount("rom");

#ifdef _WIN32
    HANDLE h = CreateFileA("mod.bin", DELETE | GENERIC_READ, 7, NULL, OPEN_EXISTING, 0, NULL);   // as a virus scanner
    uint64_t n;
    uint8_t *b = plat_file_read("mod.bin", &n);
    f = plat_file_open("mod.bin");
    CHECK(h != INVALID_HANDLE_VALUE && f && b, "a file open with DELETE access: plat_file_open %s, plat_file_read %s",
          f ? "opens" : "fails", b ? "reads" : "fails");
    free(b);
    plat_file_close(f);
    CloseHandle(h);
#endif

    uint64_t file = 0, got = 0;
    char text[4] = {0};
    CHECK(!romfs_open(&file, "rom:/a.bin", FS_OPEN_READ) && !romfs_read(&got, file, 0, text, 3) && !strcmp(text, "mod") &&
          !slept, "a mod's file");
    romfs_close(file);
    hold(1000);
    file = 0;
    CHECK(!romfs_open(&file, "rom:/a.bin", FS_OPEN_READ) && file && slept >= 1000, "a mod's file held for a second");
    if (file) romfs_close(file);
    slept = 0;
    hold(1u << 30);
    expect_fatal = "cannot be opened";
    romfs_open(&file, "rom:/a.bin", FS_OPEN_READ);
    CHECK(0, "a file held for good was opened");
    return result();
}
