"""Check the audout:u and csrng services (runtime/audout.c) on the virtual clock, without a sound device or game data.

Usage: python tests/audout_check.py --cc <clang> [--sdl <include dir of SDL3>] [--ldflags "<linker flags>"]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include "audout.c"

static uint64_t events;
static IpcSession made;
static uint32_t next_handle = 100;
void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_fatal(const char *fmt, ...) { fprintf(stderr, "fatal: %s\n", fmt); abort(); }
const char *cfg_get(const char *k) { return !strcmp(k, "TOTK_AUDIO") ? "none" : NULL; }
unsigned cfg_version(void) { return 1; }
double cfg_double(const char *k) { (void)k; return 100; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }     // the checks below are not racy enough to need real locks
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
int plat_random(void *out, size_t n) { memset(out, 0xa5, n); return 1; }
uint64_t kern_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
uint32_t kern_event_new(void) { return next_handle++; }
uint32_t kern_event_readable(uint32_t h) { return h + 1000; }
void kern_event_signal(uint32_t h) { (void)h; __atomic_add_fetch(&events, 1, __ATOMIC_SEQ_CST); }
void kern_handle_close(uint32_t h) { (void)h; }
uint32_t ipc_session_new(const char *n, IpcHandler h, void *st, void (*c)(void *)) { made = (IpcSession){n, h, st, c, 1}; return 77; }
void ipc_out(IpcResponse *rs, const void *p, uint32_t n) { memcpy(rs->data + rs->data_size, p, n); rs->data_size += n; }
const void *ipc_arg(const IpcRequest *rq, uint32_t off, uint32_t n) { assert(off + n <= rq->data_size); return rq->data + off; }
void *ipc_guest(uint64_t a, uint64_t n) { (void)n; return (void *)(uintptr_t)a; }
void ipc_unimplemented(const IpcSession *s, const IpcRequest *rq, IpcResponse *rs) { (void)s; (void)rq; rs->result = 0xF601; }

static IpcResponse call(IpcSession *s, IpcRequest *rq, unsigned cmd, const void *args, uint32_t n) {
    IpcResponse rs = {0};
    rq->cmd = cmd; rq->data = args; rq->data_size = n;
    s->handler(s, rq, &rs);
    return rs;
}
static uint32_t out32(const IpcResponse *rs, unsigned i) { uint32_t v; memcpy(&v, rs->data + 4 * i, 4); return v; }
static void sleep_ms(int ms) { usleep(ms * 1000); }

int main(void) {
    IpcSession mgr = {"audout:u", audout_manager_handler, NULL, NULL, 1};
    IpcRequest rq;
    char name[0x20];

    memset(&rq, 0, sizeof rq);
    rq.nc = 1; rq.c[0] = (IpcBuffer){(uintptr_t)name, sizeof name, 0};
    IpcResponse rs = call(&mgr, &rq, 2, NULL, 0);          // ListAudioOutsAuto
    assert(rs.result == 0 && out32(&rs, 0) == 1 && !strcmp(name, "DeviceOut") && rs.nxout == 1);

    uint8_t open_args[16] = {0};                            // rate 0, channels 0: the defaults
    memset(&rq, 0, sizeof rq);
    rq.nb = 1; rq.b[0] = (IpcBuffer){(uintptr_t)name, sizeof name, 0};
    rs = call(&mgr, &rq, 1, open_args, sizeof open_args);   // OpenAudioOut
    assert(rs.result == 0 && rs.nmove == 1 && out32(&rs, 0) == 48000 && out32(&rs, 1) == 2 && out32(&rs, 2) == 2 &&
           out32(&rs, 3) == 1);
    IpcSession *out = &made;

    memset(&rq, 0, sizeof rq);
    rs = call(out, &rq, 4, NULL, 0);                        // RegisterBufferEvent
    assert(rs.ncopy == 1 && rs.copy[0] >= 1000);

    static int16_t pcm[2][480 * 2];                         // 10 ms each
    AudioOutBuffer d[2];
    uint64_t tags[2] = {0x11, 0x22};
    for (int i = 0; i < 2; i++) {
        d[i] = (AudioOutBuffer){0, (uintptr_t)pcm[i], sizeof pcm[i], sizeof pcm[i], 0};
        memset(&rq, 0, sizeof rq);
        rq.na = 1; rq.a[0] = (IpcBuffer){(uintptr_t)&d[i], sizeof d[i], 0};
        rs = call(out, &rq, 3, &tags[i], 8);                // AppendAudioOutBuffer
        assert(rs.result == 0);
    }
    memset(&rq, 0, sizeof rq);
    rs = call(out, &rq, 9, NULL, 0);
    assert(out32(&rs, 0) == 2);
    uint64_t tag = 0x22;
    rs = call(out, &rq, 6, &tag, 8);                        // ContainsAudioOutBuffer
    assert(rs.data[0] == 1);
    sleep_ms(40);                                           // stopped: nothing plays
    rs = call(out, &rq, 9, NULL, 0);
    assert(out32(&rs, 0) == 2 && events == 0);

    call(out, &rq, 1, NULL, 0);                             // Start
    rs = call(out, &rq, 0, NULL, 0);
    assert(out32(&rs, 0) == 0);
    sleep_ms(60);                                           // 20 ms of audio has been played by now
    rs = call(out, &rq, 9, NULL, 0);
    assert(out32(&rs, 0) == 0 && events >= 1);
    uint64_t got[4] = {9, 9, 9, 9};
    memset(&rq, 0, sizeof rq);
    rq.b[0] = (IpcBuffer){(uintptr_t)got, sizeof got, 0}; rq.nb = 1;
    rs = call(out, &rq, 5, NULL, 0);                        // GetReleasedAudioOutBuffers, in append order
    assert(out32(&rs, 0) == 2 && got[0] == 0x11 && got[1] == 0x22 && got[2] == 0);
    memset(&rq, 0, sizeof rq);
    rs = call(out, &rq, 10, NULL, 0);                       // played sample count
    uint64_t played; memcpy(&played, rs.data, 8);
    assert(played == 960);

    d[0].data_size = sizeof pcm[0];                         // a buffer flushed before it plays
    rq.na = 1; rq.a[0] = (IpcBuffer){(uintptr_t)&d[0], sizeof d[0], 0};
    uint64_t t3 = 0x33;
    call(out, &rq, 3, &t3, 8);
    memset(&rq, 0, sizeof rq);
    rs = call(out, &rq, 11, NULL, 0);                       // FlushAudioOutBuffers
    assert(rs.data[0] == 1);
    rs = call(out, &rq, 9, NULL, 0);
    assert(out32(&rs, 0) == 0);

    float vol = 0.5f;
    call(out, &rq, 12, &vol, 4);
    rs = call(out, &rq, 13, NULL, 0);
    float back; memcpy(&back, rs.data, 4);
    assert(back == 0.5f);
    rs = call(out, &rq, 99, NULL, 0);
    assert(rs.result == 0xF601);
    out->close(out->state);

    IpcSession rng = {"csrng", csrng_handler, NULL, NULL, 1};
    uint8_t bytes[16] = {0};
    memset(&rq, 0, sizeof rq);
    rq.nb = 1; rq.b[0] = (IpcBuffer){(uintptr_t)bytes, sizeof bytes, 0};
    uint64_t want = sizeof bytes;
    rs = call(&rng, &rq, 0, &want, 8);
    assert(rs.result == 0 && bytes[0] == 0xa5 && bytes[15] == 0xa5);
    puts("audout: ok");
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    ap.add_argument('--sdl', default='', help='SDL3 include directory (default: pkg-config sdl3)')
    ap.add_argument('--ldflags', default='', help='linker flags for SDL3 (default: pkg-config --libs sdl3)')
    args = ap.parse_args()
    cflags = ['-I', args.sdl] if args.sdl else subprocess.run(['pkg-config', '--cflags', 'sdl3'], capture_output=True,
                                                               text=True).stdout.split()
    libs = args.ldflags.split() if args.ldflags else subprocess.run(['pkg-config', '--libs', 'sdl3'], capture_output=True,
                                                                    text=True).stdout.split()
    with tempfile.TemporaryDirectory(prefix='totk-audout-') as tmp:
        source = Path(tmp) / 'check.c'
        source.write_text(HARNESS)
        exe = Path(tmp) / ('check.exe' if os.name == 'nt' else 'check')
        subprocess.run([args.cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Wno-bitwise-instead-of-logical', '-I', str(ROOT / 'runtime'), *cflags, str(source),
                        *libs, '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()
