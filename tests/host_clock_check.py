"""Compile the C library clock overrides cut from runtime/ov_system.c and run them over a fake host clock."""
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HEAD = r'''
#include <stdint.h>
#include <stdio.h>
typedef struct { void *p; uint64_t x0; } Cpu;
#define arg_p(c, i) ((c)->p)
#define ret_x(c, v) ((c)->x0 = (uint64_t)(v))
#define TIME_R_INVALID 0x1234u
static uint64_t now_ns;
static uint64_t plat_unix_time_ns(void) { return now_ns; }
static int logs;
#define rt_log(...) (logs++)
static int32_t plat_xchg32(volatile int32_t *p, int32_t v) { int32_t o = *p; *p = v; return o; }
'''

TAIL = r'''
#define CHECK(x) do { if (!(x)) { printf("host_clock_check: line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void) {
    int64_t ts[3] = {-1, -1, 77};
    Cpu c = {ts, 99};
    now_ns = 1798416000123456789ull;   // 2026-12-28
    ov_realtime_timespec(&c);
    CHECK(c.x0 == 0 && ts[0] == 1798416000 && ts[1] == 123456789 && ts[2] == 77);
    Cpu s = {0, 0};
    ov_system_clock_now(&s);   // microseconds, the same instant
    CHECK(s.x0 == 1798416000123456ull && (int64_t)(s.x0 / 1000000) == ts[0]);
    now_ns -= 3600ull * 1000000000u;   // the PC clock set back an hour: follows it, never 0
    ov_realtime_timespec(&c);
    ov_system_clock_now(&s);
    CHECK(c.x0 == 0 && ts[0] == 1798416000 - 3600 && (int64_t)(s.x0 / 1000000) == ts[0]);
    CHECK(logs == 2);   // one line for each clock, not one per read
    Cpu null = {0, 0};
    ov_realtime_timespec(&null);
    CHECK(null.x0 == TIME_R_INVALID);
    printf("host_clock_check: ok\n");
    return 0;
}
'''


def main():
    cc = next((c for c in (os.environ.get('CC'), 'clang', 'gcc') if c and shutil.which(c)), None)
    if not cc:
        raise SystemExit('no C compiler (set CC)')
    src = (ROOT / 'runtime' / 'ov_system.c').read_text(encoding='utf-8')
    block = src[src.index('static void ov_system_clock_now('):src.index('// ---- end of the C library clocks')]
    for symbol in ('41GetStandardUserSystemClockCurrentTimespecEP8timespec',
                   '43GetAdjustableUserSystemClockCurrentTimespecEP8timespec'):
        assert f'HOST_OVERRIDE("_ZN2nn4time{symbol}", ov_realtime_timespec);' in src, symbol
    work = ROOT / 'build' / 'test' / 'host_clock'
    work.mkdir(parents=True, exist_ok=True)
    c_file, exe = work / 'host_clock_check.c', work / 'host_clock_check'
    c_file.write_text(HEAD + block + TAIL, encoding='utf-8')
    subprocess.check_call([cc, '-std=gnu11', '-O1', '-Wall', '-Werror', str(c_file), '-o', str(exe)])
    return subprocess.run([str(exe)]).returncode


if __name__ == '__main__':
    sys.exit(main())
