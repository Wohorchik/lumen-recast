// PARITY old=runtime/audio_effects.c,runtime/audio_reverb.c rename=audio_effect_create,audio_effect_free,audio_effect_update,audio_effect_process,audio_effect_statistics,audio_reverb_create,audio_reverb_free,audio_reverb_update,audio_reverb_process lib=lumen_rt
// The DSP effects: the C functions against the Rust ones, bit for bit, on parameters as the game sends them and on
// damaged ones, with updates between frames.
//   audio_parity [rounds] [seed]; exit 1 on the first difference.
//
// The C files must not be compiled to fused multiply-adds: with -march=x86-64-v3 add -ffp-contract=off (without -march
// clang has no FMA to use).
//
// Three kinds of input are left out, because the C code's answer to them is not one to keep:
//   - a 3D reverb updated to a sample rate at which the reflection delay is longer than the line made for the first
//     rate: audio_reverb.c delay_tap takes reflection_time unchecked and reads past its memory, Rust takes the line's
//     whole length. The mixer makes a new reverb for a new rate, so the game never gets there;
//   - a 3D reverb with a reference frequency of 0 (or one whose sine is 0): the C code divides by it and answers NaN
//     from then on, Rust takes the limits. That Rust's answer is a number is checked;
//   - a standard reverb whose decay is an hour or more while its high frequencies decay faster: the damping over one
//     line rounds to none, and the C code divides 0 by 0 (audio_effects.c audio_effect_update, c=). Rust takes 0.
//
// A NaN equals any NaN: its sign and payload follow the order the compiler puts two operands
// in, which the C language leaves open.
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_effects.h"
#include "audio_reverb.h"

AudioEffectDsp *old_audio_effect_create(unsigned type, const void *param, unsigned revision);
void old_audio_effect_free(AudioEffectDsp *s);
void old_audio_effect_update(AudioEffectDsp *s, const void *param);
void old_audio_effect_process(AudioEffectDsp *s, float *const input[6], float *const output[6], int frames);
void old_audio_effect_statistics(AudioEffectDsp *s, void *output, unsigned bytes);
Reverb3d *old_audio_reverb_create(const Reverb3dParam *p);
void old_audio_reverb_free(Reverb3d *s);
void old_audio_reverb_update(Reverb3d *s, const Reverb3dParam *p);
void old_audio_reverb_process(Reverb3d *s, float *const input[6], float *const output[6], int frames);

static uint64_t seed, rs;
static long round_no;
static int step_no;

static uint32_t rnd(void) {   // splitmix64
    uint64_t z = rs += 0x9E3779B97F4A7C15ull;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ z >> 27) * 0x94D049BB133111EBull;
    return (uint32_t)(z >> 32);
}
static uint32_t below(uint32_t n) { return (uint32_t)((uint64_t)rnd() * n >> 32); }
static int one_in(uint32_t n) { return !below(n); }
static float between(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) * 0x1p-24f; }

static void fail(const char *what) {
    printf("audio_parity: DIFFERENCE in %s: round %ld, step %d, seed %llu\n", what, round_no, step_no,
           (unsigned long long)seed);
    exit(1);
}

// ---- rt_fatal: the message is kept and the call that made it is left. Nothing is unwound: the Rust functions hold
// nothing when they call it. Without a frame longjmp does not try to on Windows either.
#ifdef _WIN32
#define MARK(buf) _setjmp(buf, NULL)
#else
#define MARK(buf) setjmp(buf)
#endif
static jmp_buf leave;
static const char *last_fatal;

__attribute__((noreturn)) void rt_fatal(const char *fmt, ...) {
    last_fatal = fmt;
    longjmp(leave, 1);
}

// One call that may end in rt_fatal: a creation when *s is NULL, else an update. The message, NULL when it returned.
// A function of its own and never inlined, so that nothing of the caller's lives across the jump.
static __attribute__((noinline)) const char *attempt(int rust, int type, void **s, const void *p, unsigned revision) {
    last_fatal = NULL;
    if (MARK(leave)) return last_fatal;
    if (type == 5) {
        if (*s) (rust ? audio_reverb_update : old_audio_reverb_update)(*s, p);
        else *s = (rust ? audio_reverb_create : old_audio_reverb_create)(p);
    } else {
        if (*s) (rust ? audio_effect_update : old_audio_effect_update)(*s, p);
        else *s = (rust ? audio_effect_create : old_audio_effect_create)((unsigned)type, p, revision);
    }
    return NULL;
}

static void same_fatal(const char *c, const char *r, const char *what) {
    if (!c != !r || (c && strcmp(c, r))) {
        printf("C stops with \"%s\", Rust with \"%s\"\n", c ? c : "nothing", r ? r : "nothing");
        fail(what);
    }
}

// ---- parameters

enum { DELAY = 3, REVERB = 4, REVERB3D = 5, COMPRESSOR = 9 };

static const char *name_of(int type) {
    return type == DELAY ? "delay" : type == REVERB ? "reverb" : type == COMPRESSOR ? "compressor" : "reverb3d";
}

typedef union {
    AudrenDelayParam delay;
    AudrenReverbParam reverb;
    AudrenCompressorParam compressor;
    Reverb3dParam reverb3d;
    uint32_t word[24];
} Param;

static unsigned some_khz(void) {
    static const unsigned usual[] = {48, 48, 48, 32, 16, 8, 1, 192};
    return one_in(4) ? 1 + below(192) : usual[below(8)];
}
static uint16_t some_channels(void) { static const uint16_t n[] = {1, 2, 4, 6}; return n[below(4)]; }
static uint32_t gain14(void) { return one_in(6) ? 0 : one_in(12) ? 16384 : one_in(20) ? rnd() : below(18000); }

static Param good(int type) {
    Param p;
    memset(&p, 0, sizeof p);
    for (int i = 0; i < 12; i++) p.delay.input[i % 6] = (uint8_t)rnd(), p.delay.output[i % 6] = (uint8_t)rnd();
    p.delay.channels = some_channels();   // the four layouts begin alike
    p.delay.channel_max = one_in(2) ? 6 : p.delay.channels;
    if (type == DELAY) {
        AudrenDelayParam *d = &p.delay;
        d->delay_max = one_in(2000) ? 20000 : one_in(8) ? below(3) : below(300);
        d->delay = one_in(4) ? d->delay_max : below(d->delay_max + 1);
        d->sample_rate = (some_khz() * 1000 + (one_in(4) ? below(1000) : 0)) << 14 | (one_in(4) ? below(16384) : 0);
        d->in_gain = gain14(), d->feedback = gain14(), d->out_gain = gain14(), d->dry_gain = gain14();
        d->spread = gain14(), d->lowpass = gain14();
    } else if (type == REVERB) {
        AudrenReverbParam *r = &p.reverb;
        unsigned khz = some_khz();
        r->sample_rate = (int32_t)(khz << 14 | (khz < 192 && one_in(4) ? below(16384) : 0));
        r->early_mode = (int32_t)below(5), r->late_mode = (int32_t)below(4);
        r->early_gain = (int32_t)gain14(), r->late_gain = (int32_t)gain14(), r->reverb_gain = (int32_t)gain14();
        r->out_gain = (int32_t)gain14(), r->dry_gain = (int32_t)gain14();
        r->pre_delay = one_in(3) ? 0 : (int32_t)(one_in(8) ? rnd() >> 1 : below(400 * 16384));
        r->decay = 1 + (int32_t)(one_in(10) ? below(100) : below(20 * 16384));
        r->hf_decay = 1 + (int32_t)(one_in(10) ? 16302 + below(3) : below(16384));
        r->coloration = (int32_t)below(16385);
    } else if (type == COMPRESSOR) {
        AudrenCompressorParam *c = &p.compressor;
        c->sample_rate = 48000 << 14;
        c->threshold = one_in(8) ? 0 : between(-60, 3);
        c->ratio = one_in(6) ? 1 : between(.2f, 20);
        c->attack_time = (int32_t)rnd(), c->release_time = (int32_t)rnd();
        c->input_gain = one_in(8) ? (float)below(2) : between(0, 1);
        c->attack = one_in(8) ? (float)below(2) : between(0, 1);
        c->release = one_in(8) ? (float)below(2) : between(0, .1f);
        c->output_gain = one_in(4) ? 0 : between(-40, 20);
        c->makeup = (uint8_t)below(2), c->statistics = (uint8_t)below(2), c->reset_statistics = one_in(4);
    } else {
        Reverb3dParam *r = &p.reverb3d;
        r->sample_rate = one_in(4) ? 1000 + below(191001) : some_khz() * 1000;
        r->room_hf = one_in(4) ? 0 : between(-10000, 100);
        r->hf_reference = one_in(50) ? 0 : between(20, 24000);
        r->decay_time = one_in(8) ? between(1e-6f, .1f) : between(.1f, 20);
        r->hf_decay_ratio = one_in(6) ? 1 : between(.1f, 2);
        r->room_gain = one_in(3) ? 0 : between(-10000, 0);
        r->reflections_gain = between(-10000, 1000), r->reverb_gain = between(-10000, 2000);
        r->diffusion = one_in(5) ? 0 : between(0, 100);
        r->reflection_delay = one_in(6) ? 0 : between(0, .3f);
        r->reverb_delay = one_in(6) ? .4f - r->reflection_delay : between(0, .1f);
        r->density = one_in(3) ? 100.f * (float)below(2) : between(0, 100);
        r->dry_gain = one_in(4) ? 0 : between(0, 1);
    }
    uint8_t status = (uint8_t)(one_in(3) ? 2 : below(4));
    if (type == DELAY) p.delay.status = status;
    else if (type == REVERB) p.reverb.status = status;
    else if (type == COMPRESSOR) p.compressor.status = status;
    else p.reverb3d.status = status;
    return p;
}

static float odd_float(void) {
    static const float odd[] = {0, -0.f, 1e-45f, -1e-40f, 1e-38f, 1, -1, 3e38f, -3e38f, INFINITY, -INFINITY, NAN, -NAN,
                                2147483648.f, 1e20f, 1e-20f};
    return odd[below(16)];
}

// One to three fields become something no game sends.
static void garble(Param *p, int type) {
    unsigned words = type == DELAY ? 14 : type == REVERB ? 17 : type == COMPRESSOR ? 14 : 19;
    for (uint32_t n = 1 + below(3); n; n--) {
        static const uint32_t odd[] = {0, 1, 2, 3, 0x7fffffff, 0x80000000, 0xffffffff, 16384, 0x4000000, 0x00060006};
        uint32_t *w = &p->word[3 + below(words - 3)];
        switch (below(4)) {
        case 0: *w = rnd(); break;
        case 1: *w = odd[below(10)]; break;
        case 2: { float f = odd_float(); memcpy(w, &f, 4); break; }
        default: *w ^= 1u << below(32);
        }
    }
}

// Keeps in p what an update cannot change, as the mixer does (it makes a new effect otherwise).
static void keep_dimensions(Param *p, const Param *made, int type) {
    if (type != REVERB3D || !one_in(4)) p->delay.channels = made->delay.channels;
    p->delay.channel_max = made->delay.channel_max;
    if (type == DELAY) {
        p->delay.sample_rate = made->delay.sample_rate, p->delay.delay_max = made->delay.delay_max;
        if (p->delay.delay > p->delay.delay_max) p->delay.delay = p->delay.delay_max;
    } else if (type == REVERB) {
        if (!one_in(16)) p->reverb.sample_rate = made->reverb.sample_rate;   // it takes any rate in the lines it has
    } else if (type == REVERB3D) {
        if (!one_in(16)) p->reverb3d.sample_rate = made->reverb3d.sample_rate;
    }
}

// Whether the C code would read past the line it made for the rate `made`.
static int past_the_line(const Reverb3dParam *u, unsigned made) {
    float ms = 1000 * (u->reflection_delay + u->reverb_delay);
    return (float)(u->sample_rate / 1000) * ms > (float)(made / 1000) * 400;
}

// Whether the C code would divide by the sine of 0.
static int no_reference(const Reverb3dParam *u) {
    float angle = 128 * .5f * u->hf_reference / (float)u->sample_rate * 3.14159265358979323846f / 180;
    return isinf(cosf(angle) / sinf(angle));
}

// Whether the damping of the shortest line (5 and 1 ms) may round to none; made: the rate the lines were made for.
static int no_damping(const AudrenReverbParam *u, int32_t made) {
    float khz = (float)(u->sample_rate >> 14), lines = 6 * fminf((float)(made >> 14), khz);
    float hf = (float)u->hf_decay / 16384, b = -3 * lines / ((float)u->decay / 16384 * khz);
    return u->decay > 0 && u->hf_decay > 0 && khz > 0 && hf < .995f && (1 / hf - 1) * 2 / 100 * (b / 10) > -1e-7f;
}

// ---- samples: two equal pools of buffers, one for each side

enum { BUFFERS = 9, FRAMES = 1024 };
static float pool_c[BUFFERS][FRAMES], pool_r[BUFFERS][FRAMES];

static void fill(float *b, int n) {
    uint32_t kind = below(12), period = 20 + below(400);
    float level = one_in(3) ? 1 : between(0, .3f);
    for (int k = 0; k < n; k++) {
        switch (kind) {
        case 0: b[k] = 0; break;
        case 1: b[k] = k == 3 ? level : 0; break;
        case 2: b[k] = between(-1, 1) * 1e-38f * (one_in(2) ? 1 : 1e-4f); break;   // denormals
        case 3: b[k] = one_in(40) ? odd_float() : between(-1, 1); break;
        case 4: b[k] = between(-1, 1) * 1e30f; break;
        case 5: case 6: b[k] = level * sinf((float)k * 6.2831853f / (float)period); break;
        default: b[k] = level * between(-1, 1);
        }
    }
    if (kind == 7 && n) b[below((uint32_t)n)] = odd_float();
}

static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static int same(float a, float b) { return bits(a) == bits(b) || (isnan(a) && isnan(b)); }

static void same_pools(const char *what) {
    if (!memcmp(pool_c, pool_r, sizeof pool_c)) return;
    for (int b = 0; b < BUFFERS; b++)
        for (int k = 0; k < FRAMES; k++)
            if (!same(pool_c[b][k], pool_r[b][k])) {
                printf("buffer %d sample %d: C %a, Rust %a\n", b, k, pool_c[b][k], pool_r[b][k]);
                fail(what);
            }
    memcpy(pool_r, pool_c, sizeof pool_c);   // NaNs of another kind only
}

// Which buffer each channel reads and writes: all its own, in place, or any at all.
static void wire(int in[6], int out[6]) {
    uint32_t how = below(4);
    for (int c = 0; c < 6; c++) {
        in[c] = how == 3 ? (int)below(BUFFERS) : c;
        out[c] = how == 3 ? (int)below(BUFFERS) : how == 2 ? (c + 1) % 6 : how == 1 ? BUFFERS - 1 - c : c;
    }
}

// ---- one effect from its creation to its end

static long made[10], refused[10], frames_done[10], live[10], stopped[10], left_out;

static void run(int type) {
    Param p = good(type);
    if (one_in(6)) garble(&p, type);
    if (type == REVERB3D && no_reference(&p.reverb3d)) p.reverb3d.hf_reference = 5000, left_out++;
    if (type == REVERB && no_damping(&p.reverb, p.reverb.sample_rate)) p.reverb.decay = 16384, left_out++;
    unsigned revision = below(16);
    uint8_t moved[sizeof p + 1];
    int shift = type != REVERB3D && one_in(4);   // the effects' parameters come at any address
    memcpy(moved + shift, &p, sizeof p);
    void *c = NULL, *r = NULL;
    const char *cf = attempt(0, type, &c, moved + shift, revision);
    same_fatal(cf, attempt(1, type, &r, moved + shift, revision), "create");
    if (cf) { refused[type]++; return; }
    made[type]++;
    int heard = 0, channels = p.delay.channels;
    for (step_no = 1 + (int)below(8); step_no; step_no--) {
        if (one_in(3)) {
            Param u = good(type);
            keep_dimensions(&u, &p, type);
            if (one_in(12)) garble(&u, type);
            if (type == REVERB3D && past_the_line(&u.reverb3d, p.reverb3d.sample_rate))
                u.reverb3d.sample_rate = p.reverb3d.sample_rate, left_out++;
            if (type == REVERB3D && no_reference(&u.reverb3d)) u.reverb3d.hf_reference = 5000, left_out++;
            if (type == REVERB && no_damping(&u.reverb, p.reverb.sample_rate)) u.reverb.decay = 16384, left_out++;
            cf = attempt(0, type, &c, &u, 0);
            same_fatal(cf, attempt(1, type, &r, &u, 0), "update");
            if (cf) { stopped[type]++; break; }   // the game has ended here: a half-changed state is never used
            channels = u.delay.channels;   // only the 3D reverb takes another number
        }
        int frames = one_in(4) ? (int)below(FRAMES + 1) : one_in(12) ? 0 : 240, in[6], out[6];
        for (int b = 0; b < BUFFERS; b++) fill(pool_c[b], FRAMES);
        memcpy(pool_r, pool_c, sizeof pool_c);
        wire(in, out);
        float *ci[6] = {0}, *co[6] = {0}, *ri[6] = {0}, *ro[6] = {0};
        for (int i = 0; i < channels; i++) {
            ci[i] = pool_c[in[i]], co[i] = pool_c[out[i]], ri[i] = pool_r[in[i]], ro[i] = pool_r[out[i]];
        }
        if (one_in(50)) frames = -(int)below(5);
        if (type == REVERB3D) {
            old_audio_reverb_process(c, ci, co, frames), audio_reverb_process(r, ri, ro, frames);
        } else {
            old_audio_effect_process(c, ci, co, frames), audio_effect_process(r, ri, ro, frames);
        }
        same_pools(name_of(type));
        if (frames > 0) frames_done[type] += frames;
        for (int k = frames / 2; k < frames; k++) heard |= co[0][k] != 0 && isfinite(co[0][k]);
        if (type != REVERB3D) {
            float cs[9], rs9[9];
            unsigned room = one_in(4) ? below(40) : 32;
            for (int i = 0; i < 9; i++) cs[i] = rs9[i] = 7;
            old_audio_effect_statistics(c, cs, room), audio_effect_statistics(r, rs9, room);
            for (int i = 0; i < 9; i++)
                if (!same(cs[i], rs9[i])) {
                    printf("value %d: C %a, Rust %a\n", i, cs[i], rs9[i]);
                    fail("statistics");
                }
        }
    }
    live[type] += heard;
    if (type == REVERB3D) old_audio_reverb_free(c), audio_reverb_free(r);
    else old_audio_effect_free(c), audio_effect_free(r);
}

// The standard reverb with a decay of a day: numbers.
static void without_damping(void) {
    for (int i = 0; i < 50; i++) {
        Param p = good(REVERB);
        p.reverb.channels = 2, p.reverb.channel_max = 6, p.reverb.sample_rate = 48 << 14;
        p.reverb.decay = 0x7fffffff, p.reverb.hf_decay = 16384 * 9 / 10, p.reverb.reverb_gain = 1;
        void *r = NULL;
        same_fatal(NULL, attempt(1, REVERB, &r, &p, 9), "create with a decay of a day");
        for (int k = 0; k < 40; k++) {
            for (int j = 0; j < 2 * FRAMES; j++) pool_r[j / FRAMES][j % FRAMES] = between(-1, 1);
            float *b[6] = {pool_r[0], pool_r[1]};
            audio_effect_process(r, b, b, FRAMES);
            for (int j = 0; j < 2 * FRAMES; j++)
                if (!isfinite(pool_r[j / FRAMES][j % FRAMES])) fail("a reverb with a decay of a day");
        }
        audio_effect_free(r);
    }
}

// The 3D reverb without a reference frequency: numbers, and an echo.
static void without_reference(void) {
    for (int i = 0; i < 200; i++) {
        Param p = good(REVERB3D);
        p.reverb3d.channels = 2;
        p.reverb3d.hf_reference = i & 1 ? 0 : -0.f;
        p.reverb3d.room_gain = p.reverb3d.reflections_gain = p.reverb3d.reverb_gain = p.reverb3d.room_hf = 0;
        p.reverb3d.decay_time = between(.1f, 5);
        p.reverb3d.reflection_delay = .02f, p.reverb3d.reverb_delay = .03f;
        void *r = NULL;
        same_fatal(NULL, attempt(1, REVERB3D, &r, &p, 0), "create without a reference frequency");
        memset(pool_r, 0, sizeof pool_r);
        pool_r[0][0] = pool_r[1][0] = 1;
        float *b[6] = {pool_r[0], pool_r[1]};
        int echo = 0;
        for (int k = 0; k < 40; k++) {
            audio_reverb_process(r, b, b, FRAMES);
            for (int j = 0; j < 2 * FRAMES; j++) {
                float v = pool_r[j / FRAMES][j % FRAMES];
                if (!(fabsf(v) < 100)) fail("a 3D reverb without a reference frequency");
                echo |= k > 0 && v != 0;
            }
            memset(pool_r, 0, sizeof pool_r);
        }
        if (!echo) fail("the echo of a 3D reverb without a reference frequency");
        audio_reverb_free(r);
    }
}

// A sweep of the values that land on the lines' ends: full and near-full density, and the longest delays, at every
// rate.
static void ends(void) {
    for (unsigned khz = 1; khz <= 192; khz++)
        for (int i = 0; i < 4; i++) {
            Param p = good(REVERB3D);
            p.reverb3d.sample_rate = khz * 1000, p.reverb3d.hf_reference = 5000;
            p.reverb3d.density = i & 1 ? 100 : 99.999992f;
            p.reverb3d.reflection_delay = i & 2 ? .4f : .3f, p.reverb3d.reverb_delay = i & 2 ? 0 : .1f;
            void *c = NULL, *r = NULL;
            const char *cf = attempt(0, REVERB3D, &c, &p, 0);
            if (cf) printf("%u kHz, density %g: C stops with \"%s\"\n", khz, p.reverb3d.density, cf);
            same_fatal(cf, attempt(1, REVERB3D, &r, &p, 0), "create at a line's end");
            old_audio_reverb_free(c), audio_reverb_free(r);
        }
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 20000;
    seed = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
    old_audio_effect_free(NULL), audio_effect_free(NULL), old_audio_reverb_free(NULL), audio_reverb_free(NULL);
    static const int types[] = {DELAY, REVERB, REVERB3D, COMPRESSOR};
    rs = seed;
    ends(), without_damping(), without_reference();
    for (round_no = 0; round_no < rounds; round_no++) {
        rs = seed * 0x100000001B3ull + (uint64_t)round_no * 0x2545F4914F6CDD1Dull;   // a round repeats by itself
        if (one_in(500)) {   // a type without a DSP
            Param p = good(DELAY);
            static const int none[] = {0, 1, 2, 6, 7, 8, 10, 255, -1};
            int type = none[below(9)];
            void *c = NULL, *r = NULL;
            const char *cf = attempt(0, type, &c, &p, 1);
            same_fatal(cf, attempt(1, type, &r, &p, 1), "create of another type");
            continue;
        }
        run(types[below(4)]);
    }
    printf("audio_parity: same: %ld rounds, seed %llu", rounds, (unsigned long long)seed);
    for (int i = 0; i < 4; i++) {
        int t = types[i];
        printf("; %s %ld made (%.0f%% of them heard, %ld samples), %ld refused, %ld refused an update", name_of(t),
               made[t], made[t] ? 100. * (double)live[t] / (double)made[t] : 0, frames_done[t], refused[t], stopped[t]);
    }
    printf("; %ld parameters left out\n", left_out);
    return 0;
}
