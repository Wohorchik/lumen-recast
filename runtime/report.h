// Crash and hang reports, game side (report.c). Active only when the launcher sets LUMEN_SESSION_DIR: it writes
// status.json (the state of this run, read by the launcher), the event ring to trace.bin, and dumps through the
// platform's crash path. Without the variable every call returns at once, so a start from a console is unchanged.
#ifndef REPORT_H
#define REPORT_H
#include <stddef.h>
#include <stdint.h>

// Event types in the ring (report_ring.h); report_collect.py maps them to names.
enum {
    RPT_EV_HANG_START = 1,
    RPT_EV_HANG_END = 2,
    RPT_EV_CRASH = 3,
    RPT_EV_DEVICE_LOST = 4,
    RPT_EV_RESTART = 5,
    RPT_EV_FATAL = 6,
};

void report_init(void);                                    // main.c, after the log is open
void report_set_state(const char *state, const char *category, uint32_t code, const char *module, uint64_t rva);
void report_crash(const char *category, uint32_t code, const char *module, uint64_t rva);   // crash_handler
void report_fatal(const char *message);                    // rt_fatal: category from the message
void report_hang(uint64_t stall_ms);                       // kernel.c hang_watch, every check of a stall
void report_resume(void);                                  // a present came back after a stall
void report_device_lost(uint32_t vk_result);               // vk_device.c
void report_restart(void);                                 // gfx_present.c, before the process is replaced
void report_clean_exit(void);                              // gfx_present.c, the window closed for good
void report_event(uint16_t type, uint32_t code, uint64_t a0, uint64_t a1);
void report_config_ready(void);                            // main.c, once rt_config() holds the paths: adds the build id
int report_dump_wanted(void);                              // LUMEN_REPORT_DUMP=1
// The session folder path joined with name, into out; 0 when there is no session or out is too small.
int report_session_path(const char *name, char *out, size_t n);

#endif
