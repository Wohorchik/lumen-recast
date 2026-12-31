// Voices of the audio renderer (runtime/audren.c, audio_mixer.c, included here) whose wave buffers hold nothing: a
// render frame must end, and it must be silent. No device, no game; the linker drops the functions that need the rest
// of the runtime:
// cc -ffunction-sections -Wl,--gc-sections -I runtime -I tests/stub tests/audio_voice_check.c -lm -o audio_voice_check
#include <signal.h>
#include <stdarg.h>
#include <unistd.h>
#include "audren.c"
#undef need
#include "audio_mixer.c"

uint32_t rt_trace;
void rt_fatal(const char *f, ...) { (void)f; _exit(2); }
void rt_log(const char *f, ...) { (void)f; }
void ipc_backtrace(void) {}

static void late(int s) {
    static const char end[] = "FAIL: a render frame never ends\n", bad[] = "FAIL: reads no sample's address\n";
    if (s == SIGALRM ? write(1, end, sizeof end - 1) : write(1, bad, sizeof bad - 1)) {}
    _exit(1);
}

static int fails;
static void check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    fails += !ok;
}

static float loudest;   // of the last frame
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
    static float out[6][MAX_FRAME];
    memset(out, 0, sizeof out);
    voice_render(&r, &v[0], out, 240);
    loudest = 0;
    for (int k = 0; k < 240; k++) loudest = fmaxf(loudest, fabsf(out[0][k]));
    advance_voice(&r, &v[0]);
    alarm(0);
    return v[0];
}

int main(void) {
    static int16_t pcm[480];
    for (int i = 0; i < 480; i++) pcm[i] = 8000;
    signal(SIGALRM, late), signal(SIGSEGV, late);
    const AudrenWaveBuffer none = {.sent = 1},
        full = {.address = (uintptr_t)pcm, .size = sizeof pcm, .end = 480},
        endless = {.address = (uintptr_t)pcm, .size = sizeof pcm, .end = 480, .loop = 1, .loop_count = -1},
        empty = {.address = (uintptr_t)pcm, .size = sizeof pcm, .loop = 1, .loop_count = -1},
        shortest = {.address = (uintptr_t)pcm, .size = sizeof pcm, .end = 100};
    check(frame(full, none).played == 240 && loudest > 0.2f, "a buffer plays one frame");
    check(frame(endless, none).played == 240, "an endless loop plays one frame");
    ServerVoice v = frame(empty, full);
    check(v.valid[0] && !v.played && !loudest, "an endless loop over nothing starves the voice, in silence");
    AudrenWaveBuffer bad = empty;
    bad.start = 300, bad.end = 200;
    v = frame(bad, full);
    check(v.valid[0] && !v.played && !loudest, "the same when it ends before it starts");
    bad = endless, bad.size = 0;
    v = frame(bad, full);
    check(v.valid[0] && !v.played && !loudest, "the same with samples but no size");
    bad = endless, bad.address = 0;
    v = frame(bad, full);
    check(v.valid[0] && !v.played && !loudest, "the same without an address");
    v = frame(shortest, empty);
    check(v.consumed == 1 && v.valid[1] && v.played == 100, "the same behind a short buffer");
    printf("audio_voice_check: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
