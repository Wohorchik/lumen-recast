// The rebuild for mod ExeFS patches the build lacks (rebuild.h). The base project's setup wrote
// build-cache\rebuild.txt (this release's does not), the command that starts its window in rebuild mode on this install
// folder, one argument per line. When an enabled mod has ExeFS patch files the build lacks (mods_exefs_pending), the
// game runs it and exits; the setup lifts and compiles them in and starts the game again.
// build-cache\rebuild.skip holds the key of the files a rebuild was started for: a rebuild that failed or was cancelled
// leaves them unbuilt, and the same set does not start it again. TOTK_MODS_REBUILD=off never starts it. Scripted runs
// (--seconds, --boot) never start it.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "mods.h"
#include "platform/platform.h"
#include "rebuild.h"

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

static char g_dir[PLAT_PATH_MAX];   // the folder of lumen.exe, with a trailing separator

static int exe_dir(char *out, size_t n) {
    if (!plat_exe_path(out, n)) return 0;
    char *cut = plat_last_sep(out);
    if (!cut) return 0;
    cut[1] = 0;
    return 1;
}

static char *read_text(const char *path) {
    uint64_t n = 0;
    char *s = (char *)plat_file_read(path, &n);
    if (s && n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) memmove(s, s + 3, (size_t)n - 2);   // a UTF-8 BOM
    return s;
}

static void rebuild_if_needed(const char *dir) {
    uint32_t key = 0x811C9DC5u;
    int patches = mods_exefs_pending(&key);
    if (!patches) return;
    char cmd_path[PLAT_PATH_MAX + 64], skip_path[PLAT_PATH_MAX + 64], skip[16] = "", want[16];
    snprintf(cmd_path, sizeof cmd_path, "%sbuild-cache" SEP "rebuild.txt", dir);
    snprintf(skip_path, sizeof skip_path, "%sbuild-cache" SEP "rebuild.skip", dir);
    snprintf(want, sizeof want, "%08X", key);
    char *old = read_text(skip_path);
    if (old) snprintf(skip, sizeof skip, "%.8s", old);
    free(old);
    const char *why = !strcmp(cfg_value("TOTK_MODS_REBUILD"), "off") ? "mods_rebuild = off"
                    : rt_config()->seconds || rt_config()->boot   ? "a scripted run"
                    : !strcmp(skip, want)                           ? "the last rebuild for them failed or was cancelled"
                                                                    : NULL;
    char *cmd = why ? NULL : read_text(cmd_path);
    if (!why && !cmd) why = "no build-cache/rebuild.txt (a build without the setup)";
    if (why) {
        rt_log("mods: %d ExeFS patch files are not built into the game; no rebuild: %s", patches, why);
        free(cmd);
        return;
    }
    const char *argv[32];
    int argc = 0;
    for (char *line = cmd; line && *line && argc < 31;) {
        char *end = strchr(line, '\n'), *next = end ? end + 1 : NULL;
        if (end) *end = 0;
        size_t n = strlen(line);
        if (n && line[n - 1] == '\r') line[n - 1] = 0;
        if (*line) argv[argc++] = line;
        line = next;
    }
    argv[argc] = NULL;
    if (argc < 2 || !plat_file_write(skip_path, want, strlen(want))) {
        rt_log("mods: %d ExeFS patch files are not built into the game; cannot start the rebuild (%s)", patches,
               cmd_path);
        free(cmd);
        return;
    }
    rt_log("mods: %d ExeFS patch files are not built into the game; starting the rebuild: %s", patches, argv[0]);
    int ok = plat_spawn(argv, dir);
    free(cmd);
    if (!ok) {
        rt_log("mods: the rebuild did not start; the game starts with the code it has");
        return;
    }
    prof_write();   // plat_exit runs no atexit handlers
    plat_exit(0);
}

void rebuild_init(void) {
    if (!ldr_count() || !exe_dir(g_dir, sizeof g_dir)) return;
    mods_scan();
    rebuild_if_needed(g_dir);
}

int rebuild_pending(void) {
    char path[PLAT_PATH_MAX + 64];
    snprintf(path, sizeof path, "%sbuild-cache" SEP "rebuild.txt", g_dir);
    uint32_t key = 0;
    return mods_exefs_pending(&key) && g_dir[0] && plat_file_exists(path);
}

void rebuild_allow(void) {
    char path[PLAT_PATH_MAX + 64];
    snprintf(path, sizeof path, "%sbuild-cache" SEP "rebuild.skip", g_dir);
    plat_fs_unlink(path);
}
