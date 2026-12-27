// The category of a fatal message (rt_fatal's format string) for status.json. Pure; tested by
// tests/report_trace_check.c.
#pragma once
#include <string.h>

// OUT_OF_MEMORY only for the words of a failed allocation or commit of memory: "save commit" (fs_host.c) and
// "is in no memory pool" (vk, nvn) are other faults.
static inline const char *report_fatal_category(const char *message) {
    static const char *const oom[] = {"out of memory", "allocation", "cannot allocate", "memory: commit",
                                      "cannot commit", "kernel: commit", "no graphics work memory"};
    for (size_t i = 0; message && i < sizeof oom / sizeof *oom; i++)
        if (strstr(message, oom[i])) return "OUT_OF_MEMORY";
    return "FATAL";
}
