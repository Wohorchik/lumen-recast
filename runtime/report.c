// See report.h. The status file is written to a temporary name and renamed, so the launcher never reads half of it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "mods.h"
#include "platform/platform.h"
#include "report.h"
#include "report_category.h"
#include "report_ring.h"

#ifdef _WIN32
#include <windows.h>
#define REPORT_RENAME(from, to) (MoveFileExA((from), (to), MOVEFILE_REPLACE_EXISTING) != 0)
#else
#define REPORT_RENAME(from, to) (rename((from), (to)) == 0)
#endif

#define HANG_WRITE_STEP_MS 1000   // hang_ms in status.json is refreshed at most once a second

static char g_dir[512];            // the session folder, "" when reports are off
static int g_on;
static int g_dump;
static int g_cfg_ready;           // rt_config() is set: only then may status.json ask for the build id (mods.c latches it)
static char g_state[24] = "running";
static char g_category[48];
static uint32_t g_code;
static char g_module[128];
static uint64_t g_rva;
static uint64_t g_started_ns;
static uint64_t g_hang_ms;
static uint64_t g_hang_written_ms;
static int g_trace_hang_done;     // the trace is written once per stall
static char g_status_path[600];

static void json_str(FILE *f, const char *s) {
    fputc('"', f);
    for (; s && *s; s++) {
        if (*s == '"' || *s == '\\') fputc('\\', f);
        if ((unsigned char)*s < 0x20) { fputc(' ', f); continue; }
        fputc(*s, f);
    }
    fputc('"', f);
}

static void status_write(void) {
    if (!g_on) return;
    char tmp[620];
    snprintf(tmp, sizeof tmp, "%s.tmp", g_status_path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, "{\n  \"schema\": 1,\n  \"pid\": %u,\n  \"version\": ", (unsigned)plat_process_id());
    json_str(f, rt_port_version);
    fprintf(f, ",\n  \"game\": %d,\n  \"build_id\": ", 202);
    json_str(f, g_cfg_ready ? mods_main_build_id() : "");   // mods_main_build_id keeps its first answer for the run
    fputs(",\n  \"state\": ", f);
    json_str(f, g_state);
    fputs(",\n  \"category\": ", f);
    json_str(f, g_category);
    fprintf(f, ",\n  \"code\": \"0x%08x\",\n  \"module\": ", (unsigned)g_code);
    json_str(f, g_module);
    fprintf(f, ",\n  \"rva\": \"0x%llx\",\n  \"uptime_ms\": %llu,\n  \"hang_ms\": %llu\n}\n",
            (unsigned long long)g_rva, (unsigned long long)((plat_now_ns() - g_started_ns) / 1000000u),
            (unsigned long long)g_hang_ms);
    fclose(f);
    REPORT_RENAME(tmp, g_status_path);
}

// Category names as the launcher and the collector show them: "access violation" -> ACCESS_VIOLATION.
static void category_name(const char *what, char *out, size_t n) {
    size_t i = 0;
    for (; what && what[i] && i + 1 < n; i++) {
        char c = what[i];
        out[i] = c == ' ' ? '_' : (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    out[i] = 0;
}

static void trace_write(void) {
    if (!g_on) return;
    static RptEvent snap[REPORT_RING_N];   // static: a crash does not need the stack for 16 KiB
    ring_copy(snap);
    char path[600];
    snprintf(path, sizeof path, "%s/trace.bin", g_dir);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(snap, sizeof snap[0], REPORT_RING_N, f);
    fclose(f);
}

void report_init(void) {
    const char *dir = getenv("LUMEN_SESSION_DIR");
    if (!dir || !*dir) return;
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    snprintf(g_status_path, sizeof g_status_path, "%s/status.json", g_dir);
    g_on = 1;
    const char *dump = getenv("LUMEN_REPORT_DUMP");
    g_dump = dump && dump[0] == '1';
    g_started_ns = plat_now_ns();
    status_write();
}

void report_config_ready(void) {
    g_cfg_ready = 1;
    status_write();
}

int report_dump_wanted(void) { return g_on && g_dump; }

int report_session_path(const char *name, char *out, size_t n) {
    if (!g_on || !out || n == 0) return 0;
    int k = snprintf(out, n, "%s/%s", g_dir, name);
    return k > 0 && (size_t)k < n;
}

void report_set_state(const char *state, const char *category, uint32_t code, const char *module, uint64_t rva) {
    if (!g_on) return;
    snprintf(g_state, sizeof g_state, "%s", state);
    snprintf(g_category, sizeof g_category, "%s", category ? category : "");
    g_code = code;
    snprintf(g_module, sizeof g_module, "%s", module ? module : "");
    g_rva = rva;
    status_write();
}

void report_crash(const char *what, uint32_t code, const char *module, uint64_t rva) {
    char cat[48];
    category_name(what, cat, sizeof cat);
    report_event(RPT_EV_CRASH, code, rva, 0);
    report_set_state("crash", cat, code, module, rva);
    trace_write();
}

// The window was closed and the game ends (gfx_window_closed, no restart): not a crash.
void report_clean_exit(void) {
    if (!g_on || strcmp(g_state, "running") != 0) return;
    report_set_state("exited", "", 0, NULL, 0);
}

void report_fatal(const char *message) {
    if (!g_on) return;
    report_event(RPT_EV_FATAL, 70, 0, 0);
    // A lost device ends in rt_fatal too: the status keeps the cause.
    if (strcmp(g_state, "device_lost") != 0)
        report_set_state("fatal", report_fatal_category(message), 70, NULL, 0);
    trace_write();
}

void report_hang(uint64_t stall_ms) {
    if (!g_on) return;
    if (!g_trace_hang_done) {
        g_trace_hang_done = 1;
        report_event(RPT_EV_HANG_START, 0, stall_ms, 0);
        trace_write();
    }
    g_hang_ms = stall_ms;
    if (strcmp(g_state, "hang") != 0 || stall_ms - g_hang_written_ms >= HANG_WRITE_STEP_MS) {
        g_hang_written_ms = stall_ms;
        report_set_state("hang", "", 0, NULL, 0);
    }
}

void report_resume(void) {
    if (!g_on || strcmp(g_state, "hang") != 0) return;
    report_event(RPT_EV_HANG_END, 0, g_hang_ms, 0);
    g_trace_hang_done = 0;
    g_hang_ms = 0;
    g_hang_written_ms = 0;
    report_set_state("running", "", 0, NULL, 0);
}

void report_device_lost(uint32_t vk_result) {
    if (!g_on) return;
    report_event(RPT_EV_DEVICE_LOST, vk_result, 0, 0);
    report_set_state("device_lost", "DEVICE_LOST", vk_result, NULL, 0);
    trace_write();
}

void report_restart(void) {
    report_event(RPT_EV_RESTART, 0, 0, 0);
    trace_write();
}

void report_event(uint16_t type, uint32_t code, uint64_t a0, uint64_t a1) {
    if (!g_on) return;
    ring_record(type, (uint16_t)plat_thread_id(), plat_now_ns(), code, (uint32_t)a0, a1);
}
