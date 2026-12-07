"""Check runtime/unknown.c (TOTK_UNKNOWN) without game data: the default mode is fatal, TOTK_UNKNOWN=log tolerates and
lists each unknown call once.

Usage: python tests/unknown_check.py --cc <clang>
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include "unknown.c"

static char logbuf[16384];
const char *cfg_get(const char *key) { return !strcmp(key, "TOTK_UNKNOWN") ? getenv("TOTK_UNKNOWN") : NULL; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    size_t n = strlen(logbuf);
    vsnprintf(logbuf + n, sizeof logbuf - n, fmt, ap);
    va_end(ap);
    strcat(logbuf, "\n");
}
static int lines(const char *needle) {
    int n = 0;
    for (const char *p = logbuf; (p = strstr(p, needle)); p++) n++;
    return n;
}

int main(int argc, char **argv) {
    (void)argc;
    if (!strcmp(argv[1], "default")) {   // TOTK_UNKNOWN unset or fatal: nothing is tolerated and nothing is recorded
        assert(rt_unknown("svc", "0x99", "main+4") == 0);
        assert(rt_unknown_tolerated() == 0);
        assert(rt_unknown_count() == 0);
        rt_unknown_report();
        assert(logbuf[0] == 0);
        return 0;
    }
    if (!strcmp(argv[1], "bogus")) {     // a value that is neither log nor fatal: fatal, and the log says so
        assert(rt_unknown("svc", "0x99", NULL) == 0 && lines("neither log nor fatal") == 1);
        return 0;
    }
    assert(rt_unknown("svc", "0x99", "main+4") == 1);
    assert(rt_unknown("svc", "0x99", "other+8") == 1);              // the same call again: counted, not logged
    assert(rt_unknown("svc", "0x99", "other+8") == 1);
    assert(rt_unknown("ipc", "audout:u#9", "wwise+0x10") == 1);
    assert(rt_unknown("ipc", "0x99", NULL) == 1);                   // the same name under another kind is another entry
    assert(rt_unknown_count() == 3);
    assert(lines("unknown: svc 0x99 from main+4") == 1);            // logged on the first call, with the first caller
    assert(lines("from other+8") == 0);
    assert(lines("unknown: ipc audout:u#9 from wwise+0x10") == 1);
    assert(lines("unknown: ipc 0x99 from ?") == 1);
    rt_unknown_report();
    assert(lines("unknown: 3 different calls") == 1);
    assert(lines("unknown:\tsvc\t0x99\t3\tmain+4") == 1);
    assert(lines("unknown:\tipc\taudout:u#9\t1\twwise+0x10") == 1);
    assert(lines("unknown:\tipc\t0x99\t1\t?") == 1);
    puts("unknown: ok");
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix='totk-unknown-') as tmp:
        source = Path(tmp) / 'check.c'
        source.write_text(HARNESS)
        exe = Path(tmp) / ('check.exe' if os.name == 'nt' else 'check')
        subprocess.run([args.cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Wno-bitwise-instead-of-logical', '-I',
                        str(ROOT / 'runtime'), str(source), '-o', str(exe)], check=True)
        env = {k: v for k, v in os.environ.items() if k != 'TOTK_UNKNOWN'}
        # The mode is read once per process, so each case is its own run.
        for case, value in (('default', None), ('default', 'fatal'), ('bogus', 'maybe'), ('log', 'log')):
            run_env = dict(env)
            if value is not None:
                run_env['TOTK_UNKNOWN'] = value
            subprocess.run([str(exe), case], env=run_env, check=True)


if __name__ == '__main__':
    main()
