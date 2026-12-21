// Horizon OS audout:u (nn::audio AudioOut, IAudioOutManager and IAudioOut) and csrng.
//
// Command ids and structures follow the public switchbrew page "Audio services". The queue behaviour (buffers are
// released in the order they were appended, once played; the buffer event is signalled for every release;
// FlushAudioOutBuffers gives everything back) follows Ryujinx.Audio AudioOutputSystem and the AudioOut host of
// MacNativeGames games/pokesv/runtime/audio_out.c (both MIT, Copyright (c) Ryujinx Team and Contributors /
// MacNativeGames contributors). The output is an SDL3 audio stream per AudioOut instead of Core Audio.
//
// Each AudioOut owns an SDL audio stream in the guest's format (PCM16, 48 kHz by default, 1/2/6 channels; SDL converts
// to the device). AppendAudioOutBuffer copies the samples into the stream at once. A buffer counts as played when the
// stream has handed its last byte to the device, so played = bytes put - bytes still queued. A small thread polls that
// every 2 ms, releases the played buffers and signals the buffer event, which paces the game by the real device clock.
// While the AudioOut is stopped the stream is paused and nothing is played or released. With TOTK_AUDIO=none (or no
// device) a virtual clock plays the buffers in real time instead. The stream's gain carries the game's volume and
// TOTK_VOLUME like the audio renderer's output.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "audout.h"
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "test_repeat.h"

enum { STATE_STARTED = 0, STATE_STOPPED = 1, FORMAT_PCM16 = 2, DEFAULT_RATE = 48000, QUEUE_MAX = 64, NAME_BYTES = 0x20 };

// The client's AudioOutBuffer (nn::audio::AudioOutBuffer, libnx AudioOutBuffer).
typedef struct { uint64_t next, sample_buffer, capacity, data_size, data_offset; } AudioOutBuffer;
_Static_assert(sizeof(AudioOutBuffer) == 0x28, "AudioOutBuffer");

typedef struct { uint64_t tag, end; } Queued;   // end: stream_put once the buffer's last byte is in the stream

typedef struct {
    PlatMutex lock;
    SDL_Thread *thread;
    _Atomic int running;
    SDL_AudioStream *stream;                    // NULL: virtual clock
    uint32_t rate, channels, state, event;
    float volume;                               // the game's SetAudioOutVolume
    unsigned volume_seen;                       // cfg_version the gain was computed for, ~0u: not yet
    uint64_t stream_put;                        // bytes put since the last flush
    uint64_t retired;                           // bytes played before the last flush
    uint64_t virtual_played, virtual_ns;        // virtual clock: bytes played this epoch, time of the last advance
    Queued queue[QUEUE_MAX]; unsigned nqueue;   // appended and not yet played, oldest first
    uint64_t released[QUEUE_MAX]; unsigned nreleased;   // played, not yet collected by GetReleasedAudioOutBuffers
} AudioOut;

static uint32_t frame_bytes(const AudioOut *o) { return 2u * o->channels; }

// Bytes of this epoch the device has taken. Lock held.
static uint64_t played_epoch(AudioOut *o) {
    if (o->stream) {
        int queued = SDL_GetAudioStreamQueued(o->stream);
        uint64_t q = queued < 0 ? 0 : (uint64_t)queued;
        return q > o->stream_put ? 0 : o->stream_put - q;
    }
    uint64_t now = kern_now_ns();
    if (o->state == STATE_STARTED && o->virtual_ns) {
        uint64_t add = (now - o->virtual_ns) * o->rate / 1000000000ull * frame_bytes(o);
        o->virtual_played += add;
        if (o->virtual_played > o->stream_put) o->virtual_played = o->stream_put;
    }
    o->virtual_ns = now;
    return o->virtual_played;
}

static void release_head(AudioOut *o) {
    if (o->nreleased < QUEUE_MAX) o->released[o->nreleased++] = o->queue[0].tag;
    memmove(o->queue, o->queue + 1, (--o->nqueue) * sizeof *o->queue);
}

// Moves the buffers the device has played to the released list. Lock held. Returns how many.
static unsigned collect_played(AudioOut *o) {
    uint64_t played = played_epoch(o);
    unsigned n = 0;
    while (o->nqueue && o->queue[0].end <= played) {
        release_head(o);
        n++;
    }
    return n;
}

// The stream's gain: the game's volume times the player's TOTK_VOLUME percent. Lock held.
static void update_gain(AudioOut *o) {
    unsigned ver = cfg_version();
    if (!o->stream || ver == o->volume_seen) return;
    o->volume_seen = ver;
    double pct = cfg_double("TOTK_VOLUME");
    SDL_SetAudioStreamGain(o->stream, o->volume * (float)((pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100));
}

static int poll_thread(void *arg) {
    AudioOut *o = arg;
    while (atomic_load(&o->running)) {
        plat_mutex_lock(&o->lock);
        update_gain(o);
        unsigned n = o->state == STATE_STARTED ? collect_played(o) : 0;
        plat_mutex_unlock(&o->lock);
        if (n) kern_event_signal(o->event);
        SDL_Delay(2);
    }
    return 0;
}

static void open_device(AudioOut *o) {
    const char *mode = cfg_get("TOTK_AUDIO");
    if ((mode && !strcmp(mode, "none")) || cfg_get("TOTK_AUDIO_OFF")) {
        rt_log("audout: TOTK_AUDIO=none: playing on a virtual clock");
        return;
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        rt_log("audout: SDL audio init failed (%s): virtual clock", SDL_GetError());
        return;
    }
    SDL_AudioSpec spec = {SDL_AUDIO_S16, (int)o->channels, (int)o->rate};
    o->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!o->stream) rt_log("audout: no output device (%s): virtual clock", SDL_GetError());
    else SDL_PauseAudioStreamDevice(o->stream);   // opened running; Start resumes it
}

// An output buffer of the request: a type 6 buffer or, for the Auto commands, a C receive pointer (then the response
// reports the written size).
static const IpcBuffer *out_buffer(const IpcRequest *rq, int *pointer) {
    if (rq->nb && rq->b[0].size) { *pointer = 0; return &rq->b[0]; }
    if (rq->nc && rq->c[0].size) { *pointer = 1; return &rq->c[0]; }
    return NULL;
}

static const IpcBuffer *in_buffer(const IpcRequest *rq) {
    if (rq->na && rq->a[0].size) return &rq->a[0];
    if (rq->nx && rq->x[0].size) return &rq->x[0];
    return NULL;
}

static void append(AudioOut *o, const IpcRequest *rq) {
    const IpcBuffer *b = in_buffer(rq);
    if (!b || b->size < sizeof(AudioOutBuffer)) rt_fatal("audout: AppendAudioOutBuffer without a descriptor");
    AudioOutBuffer d;
    memcpy(&d, ipc_guest(b->addr, sizeof d), sizeof d);
    uint64_t tag = IPC_ARG(rq, uint64_t, 0);
    // The data starts at sample_buffer (data_offset is zero in the SDK and ignored by Ryujinx).
    uint64_t size = d.data_size - d.data_size % frame_bytes(o);
    const void *samples = size ? ipc_guest(d.sample_buffer, size) : NULL;
    plat_mutex_lock(&o->lock);
    if (o->nqueue + o->nreleased >= QUEUE_MAX) rt_fatal("audout: more than %d buffers in flight", QUEUE_MAX);
    // The first byte of an idle virtual clock starts counting now, not when the AudioOut was opened.
    if (!o->stream && o->nqueue == 0) o->virtual_ns = kern_now_ns();
    if (size) {
        if (o->stream) SDL_PutAudioStreamData(o->stream, samples, (int)size);
        o->stream_put += size;
    }
    o->queue[o->nqueue++] = (Queued){tag, o->stream_put};
    plat_mutex_unlock(&o->lock);
}

static void released(AudioOut *o, const IpcRequest *rq, IpcResponse *rs) {
    int pointer;
    const IpcBuffer *b = out_buffer(rq, &pointer);
    if (!b) rt_fatal("audout: GetReleasedAudioOutBuffers without an output buffer");
    uint64_t *out = ipc_guest(b->addr, b->size);
    uint32_t n = 0;
    plat_mutex_lock(&o->lock);
    if (o->state == STATE_STARTED) collect_played(o);
    while (n < o->nreleased && (n + 1) * 8 <= b->size) {
        out[n] = o->released[n];
        n++;
    }
    memmove(o->released, o->released + n, (o->nreleased - n) * sizeof *o->released);
    o->nreleased -= n;
    plat_mutex_unlock(&o->lock);
    if ((uint64_t)(n + 1) * 8 <= b->size) out[n] = 0;
    if (pointer) rs->xout[rs->nxout++] = (IpcBuffer){b->addr, (uint64_t)n * 8, 0};
    IPC_OUT(rs, n);
}

static void set_state(AudioOut *o, uint32_t state) {
    plat_mutex_lock(&o->lock);
    if (o->state != state) {
        if (o->stream) {
            if (state == STATE_STARTED) SDL_ResumeAudioStreamDevice(o->stream);
            else SDL_PauseAudioStreamDevice(o->stream);
        } else {
            played_epoch(o);   // settle the virtual clock at the change
        }
        o->state = state;
        if (state == STATE_STARTED) o->virtual_ns = kern_now_ns();
    }
    plat_mutex_unlock(&o->lock);
}

static void audio_out_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs) {
    AudioOut *o = s->state;
    switch (rq->cmd) {
    case 0: {   // GetAudioOutState() -> u32 (0 started, 1 stopped)
        plat_mutex_lock(&o->lock);
        uint32_t v = o->state;
        plat_mutex_unlock(&o->lock);
        IPC_OUT(rs, v);
        return;
    }
    case 1: set_state(o, STATE_STARTED); return;   // Start()
    case 2: set_state(o, STATE_STOPPED); return;   // Stop()
    case 3: case 7: append(o, rq); return;         // AppendAudioOutBuffer(u64 tag, buffer<AudioOutBuffer, 5>), ...Auto
    case 4:                                        // RegisterBufferEvent() -> handle<copy>
        rs->copy[rs->ncopy++] = kern_event_readable(o->event);
        return;
    case 5: case 8: released(o, rq, rs); return;   // GetReleasedAudioOutBuffers(buffer<u64 tags, 6>) -> u32 count, ...Auto
    case 6: {   // ContainsAudioOutBuffer(u64 tag) -> bool
        uint64_t tag = IPC_ARG(rq, uint64_t, 0);
        uint8_t found = 0;
        plat_mutex_lock(&o->lock);
        for (unsigned i = 0; i < o->nqueue; i++) found |= o->queue[i].tag == tag;
        for (unsigned i = 0; i < o->nreleased; i++) found |= o->released[i] == tag;
        plat_mutex_unlock(&o->lock);
        IPC_OUT(rs, found);
        return;
    }
    case 9: {   // GetAudioOutBufferCount() -> u32: appended and not yet fully played (Wwise treats 0 as starved)
        plat_mutex_lock(&o->lock);
        if (o->state == STATE_STARTED) collect_played(o);
        uint32_t v = o->nqueue;
        plat_mutex_unlock(&o->lock);
        IPC_OUT(rs, v);
        return;
    }
    case 10: {  // GetAudioOutPlayedSampleCount() -> u64 frames played since the start
        plat_mutex_lock(&o->lock);
        uint64_t v = (o->retired + played_epoch(o)) / frame_bytes(o);
        plat_mutex_unlock(&o->lock);
        IPC_OUT(rs, v);
        return;
    }
    case 11: {  // FlushAudioOutBuffers() -> bool: gives every pending buffer back unplayed
        plat_mutex_lock(&o->lock);
        uint8_t any = o->nqueue != 0;
        o->retired += played_epoch(o);
        while (o->nqueue) release_head(o);
        o->stream_put = 0;
        o->virtual_played = 0;
        if (o->stream) SDL_ClearAudioStream(o->stream);
        plat_mutex_unlock(&o->lock);
        if (any) kern_event_signal(o->event);
        IPC_OUT(rs, any);
        return;
    }
    case 12: {  // SetAudioOutVolume(f32)
        float v = IPC_ARG(rq, float, 0);
        plat_mutex_lock(&o->lock);
        o->volume = v;
        o->volume_seen = ~0u;
        update_gain(o);
        plat_mutex_unlock(&o->lock);
        return;
    }
    case 13: {  // GetAudioOutVolume() -> f32
        plat_mutex_lock(&o->lock);
        float v = o->volume;
        plat_mutex_unlock(&o->lock);
        IPC_OUT(rs, v);
        return;
    }
    default: ipc_unimplemented(s, rq, rs);
    }
}

static void audio_out_close(void *p) {
    AudioOut *o = p;
    atomic_store(&o->running, 0);
    SDL_WaitThread(o->thread, NULL);
    if (o->stream) SDL_DestroyAudioStream(o->stream);
    kern_handle_close(o->event);
    free(o);
}

// The device list: the one output, "DeviceOut", as a 0x20-byte name.
static void write_name(const IpcRequest *rq, IpcResponse *rs) {
    int pointer;
    const IpcBuffer *b = out_buffer(rq, &pointer);
    if (!b) return;
    uint64_t n = b->size < NAME_BYTES ? b->size : NAME_BYTES;
    char *out = ipc_guest(b->addr, n);
    memset(out, 0, n);
    memcpy(out, "DeviceOut", n < 9 ? n : 9);
    if (pointer) rs->xout[rs->nxout++] = (IpcBuffer){b->addr, n, 0};
}

void audout_manager_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: case 2: {   // ListAudioOuts() / ListAudioOutsAuto() -> (i32 count, buffer<names, 6>)
        write_name(rq, rs);
        int32_t n = 1;
        IPC_OUT(rs, n);
        return;
    }
    case 1: case 3: {   // OpenAudioOut(u32 rate, u16 channels, u16 pad, u64 aruid, pid, handle<copy>, buffer<name, 5>)
                        // -> (u32 rate, u32 channels, u32 format, u32 state, IAudioOut, buffer<name, 6>); ...Auto
        uint32_t rate = IPC_ARG(rq, uint32_t, 0);
        uint32_t channels = IPC_ARG(rq, uint16_t, 4);
        if (!rate) rate = DEFAULT_RATE;
        if (!channels) channels = 2;
        if (channels != 1 && channels != 2 && channels != 6) rt_fatal("audout: %u channels are not supported", channels);
        AudioOut *o = calloc(1, sizeof *o);
        if (!o) rt_fatal("audout: allocation");
        o->lock = (PlatMutex)PLAT_MUTEX_INIT;
        o->rate = rate;
        o->channels = channels;
        o->state = STATE_STOPPED;
        o->volume = 1.0f;
        o->volume_seen = ~0u;
        o->event = kern_event_new();
        open_device(o);
        update_gain(o);
        atomic_store(&o->running, 1);
        o->thread = SDL_CreateThread(poll_thread, "audout", o);
        if (!o->thread) rt_fatal("audout: playback thread");
        write_name(rq, rs);
        uint32_t out[4] = {rate, channels, FORMAT_PCM16, STATE_STOPPED};
        ipc_out(rs, out, sizeof out);
        rs->move[rs->nmove++] = ipc_session_new("audout:IAudioOut", audio_out_handler, o, audio_out_close);
        rt_log("audout: opened %u Hz x%u PCM16 -> %s", rate, channels, o->stream ? "SDL audio" : "virtual clock");
        return;
    }
    default: ipc_unimplemented(s, rq, rs);
    }
}

// csrng: nn::crypto::GenerateCryptographicallyRandomBytes. Command 0 GenerateRandomBytes(u64 size) fills the output
// buffer (type 6, or a receive pointer) from the host's entropy source.
void csrng_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {
        int pointer;
        const IpcBuffer *b = out_buffer(rq, &pointer);
        if (!b) return;   // a zero-length request has nothing to fill
        if (!rt_random(ipc_guest(b->addr, b->size), b->size)) rt_fatal("csrng: the host has no entropy source");
        if (pointer) rs->xout[rs->nxout++] = (IpcBuffer){b->addr, b->size, 0};
        return;
    }
    default: ipc_unimplemented(s, rq, rs);
    }
}
