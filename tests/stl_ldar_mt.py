"""Store-buffering litmus test for the STLR/LDAR helpers in cpu.h (stlN / ldaN).

ARM64 orders an STLR before a later LDAR (RCsc), so with T1: stl(x,1); r1=lda(y) and T2: stl(y,1); r2=lda(x) the outcome
r1 == r2 == 0 is impossible. Chase-Lev work-stealing deques (Pokémon Legends: Z-A's job system) depend on it. A plain
release store on x86 is a mov that can sit in the store buffer past the load, so the helper must be a full barrier.

The test runs the real cpu.h helper (must never show 0/0) and, as a control, a release-store variant (must show 0/0 on
x86, which proves the test can see the reordering). Needs no game files. Usage: stl_ldar_mt.py [--iters N]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MSYS_BIN = Path(r'C:\msys64\ucrt64\bin')
LLVM_MINGW = ROOT / 'toolchain' / 'llvm-mingw' / 'bin'


def compiler():
    # Self-contained (no capstone import): CC, then the repo's llvm-mingw, then MSYS2, then PATH.
    import shutil
    if os.environ.get('CC'):
        return os.environ['CC']
    for d in (LLVM_MINGW, MSYS_BIN):
        if (d / 'clang.exe').exists():
            return str(d / 'clang.exe')
    return shutil.which('clang') or 'clang'

SRC = r'''
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "cpu.h"

int kern_host_track;   // cpu.h reads it (no kernel in this test)
static inline void stl_release64(uint64_t a, uint64_t v) { __atomic_store_n((uint64_t *)(uintptr_t)a, v, __ATOMIC_RELEASE); }

static struct { uint64_t x __attribute__((aligned(128))); uint64_t y __attribute__((aligned(128))); } cell;
static volatile int go1, go2, done1, done2;
static uint64_t r1, r2;
static int use_release, iters;

static void *t1(void *arg) {
    (void)arg;
    for (int i = 0; i < iters; i++) {
        while (__atomic_load_n(&go1, __ATOMIC_ACQUIRE) != i + 1) {}
        if (use_release) stl_release64((uint64_t)(uintptr_t)&cell.x, 1); else stl64((uint64_t)(uintptr_t)&cell.x, 1);
        r1 = lda64((uint64_t)(uintptr_t)&cell.y);
        __atomic_store_n(&done1, i + 1, __ATOMIC_RELEASE);
    }
    return 0;
}
static void *t2(void *arg) {
    (void)arg;
    for (int i = 0; i < iters; i++) {
        while (__atomic_load_n(&go2, __ATOMIC_ACQUIRE) != i + 1) {}
        if (use_release) stl_release64((uint64_t)(uintptr_t)&cell.y, 1); else stl64((uint64_t)(uintptr_t)&cell.y, 1);
        r2 = lda64((uint64_t)(uintptr_t)&cell.x);
        __atomic_store_n(&done2, i + 1, __ATOMIC_RELEASE);
    }
    return 0;
}

static long run(int rel) {
    pthread_t a, b;
    long both_zero = 0;
    use_release = rel;
    go1 = go2 = done1 = done2 = 0;
    pthread_create(&a, 0, t1, 0);
    pthread_create(&b, 0, t2, 0);
    for (int i = 0; i < iters; i++) {
        cell.x = cell.y = 0;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        __atomic_store_n(&go1, i + 1, __ATOMIC_RELEASE);
        __atomic_store_n(&go2, i + 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&done1, __ATOMIC_ACQUIRE) != i + 1 || __atomic_load_n(&done2, __ATOMIC_ACQUIRE) != i + 1) {}
        if (r1 == 0 && r2 == 0) both_zero++;
    }
    pthread_join(a, 0);
    pthread_join(b, 0);
    return both_zero;
}

int main(int argc, char **argv) {
    iters = atoi(argv[1]);
    long ctl = run(1);
    long real = run(0);
    printf("release-store control: %ld of %d runs read 0/0 (expected > 0 on x86)\n", ctl, iters);
    printf("cpu.h stl64 + lda64:   %ld of %d runs read 0/0 (must be 0)\n", real, iters);
    int ok = real == 0;
    printf("%s%s\n", ok ? "PASSED" : "FAILED", ctl == 0 ? " (control never reordered: test inconclusive)" : "");
    return !ok;
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--runtime', type=Path, default=ROOT / 'runtime', help='directory holding cpu.h')
    ap.add_argument('--iters', type=int, default=2000000)
    args = ap.parse_args()
    env = dict(os.environ)
    if os.name == 'nt' and MSYS_BIN.exists():
        env['PATH'] = str(MSYS_BIN) + os.pathsep + env.get('PATH', '')
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'stl_ldar_mt.c'
        exe = Path(tmp) / ('stl_ldar_mt.exe' if os.name == 'nt' else 'stl_ldar_mt')
        src.write_text(SRC)
        subprocess.check_call([compiler(), '-O2', '-march=x86-64-v3', '-fno-strict-aliasing', '-I', str(args.runtime),
                               str(src), '-o', str(exe), '-lpthread'], env=env)
        return subprocess.run([str(exe), str(args.iters)], env=env).returncode


if __name__ == '__main__':
    sys.exit(main())
