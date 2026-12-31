// Voices of the audio renderer (runtime/audren.c, included here) whose wave buffers hold nothing: a render frame must
// end. No device, no game; the linker drops the functions that need the rest of the runtime:
// cc -ffunction-sections -Wl,--gc-sections -I runtime tests/audio_voice_check.c -lm -o audio_voice_check
#include <signal.h>
#include <stdarg.h>
#include <unistd.h>
#include "audren.c"

uint32_t rt_trace;
void rt_fatal(const char *f, ...) { (void)f; _exit(2); }
void rt_log(const char *f, ...) { (void)f; }
void ipc_backtrace(void) {}
uint64_t audio_voice_consumed(const AudioRenderer *r, ServerVoice *v, int frames) { (void)r; (void)v; return (uint64_t)frames; }

static void late(int s) {
    (void)s;
    static const char m[] = "FAIL: a render frame never ends\n";
    if (write(1, m, sizeof m - 1)) {}
    _exit(1);
}

static int fails;
static void check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    fails += !ok;
}

// One 5 ms frame of a voice with these two buffers; the voice after it.
static ServerVoice frame(AudrenWaveBuffer a, AudrenWaveBuffer b) {
    static ServerVoice v[1];
    memset(v, 0, sizeof v);
    AudioRenderer r = {.voices = v};
    r.param.sample_rate = 48000, r.param.sample_count = 240, r.param.voice_count = 1;
    AudrenVoiceIn in = {0};
    in.in_use = in.is_new = 1, in.play_state = PLAY_STARTED, in.sample_rate = 48000, in.pitch = 1, in.channel_count = 1;
    in.sample_format = FMT_PCM16;
    for (int i = 0; i < 4; i++) in.wave_buffers[i].sent = 1;
    in.wave_buffers[0] = a, in.wave_buffers[1] = b;
    update_voice(&r, &in);
    voices_prepare(&r);
    alarm(5);
    advance_voice(&r, &v[0]);
    alarm(0);
    return v[0];
}

int main(void) {
    static int16_t pcm[480];
    signal(SIGALRM, late);
    const AudrenWaveBuffer none = {.sent = 1},
        full = {.address = (uintptr_t)pcm, .size = sizeof pcm, .end = 480},
        endless = {.address = (uintptr_t)pcm, .size = sizeof pcm, .end = 480, .loop = 1, .loop_count = -1},
        empty = {.address = (uintptr_t)pcm, .size = sizeof pcm, .loop = 1, .loop_count = -1},
        shortest = {.address = (uintptr_t)pcm, .size = sizeof pcm, .end = 100};
    check(frame(full, none).played == 240, "a buffer plays one frame");
    check(frame(endless, none).played == 240, "an endless loop plays one frame");
    ServerVoice v = frame(empty, full);
    check(v.valid[0] && !v.played, "an endless loop over nothing starves the voice");
    v = frame(shortest, empty);
    check(v.consumed == 1 && v.valid[1] && v.played == 100, "the same behind a short buffer");
    printf("audio_voice_check: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
