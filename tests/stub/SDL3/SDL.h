// The part of SDL3 that runtime/audio_mixer.c calls, for tests without the library (tests/audio_voice_check.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct SDL_AudioStream SDL_AudioStream;
typedef uint32_t SDL_AudioDeviceID, SDL_InitFlags;
typedef struct { int format, channels, freq; } SDL_AudioSpec;
typedef void (*SDL_AudioStreamCallback)(void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount);
#define SDLCALL
#define SDL_AUDIO_F32 0x8120
#define SDL_AUDIO_F32LE SDL_AUDIO_F32
#define SDL_INIT_AUDIO 0x10u
#define SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK 0xFFFFFFFFu
bool SDL_InitSubSystem(SDL_InitFlags flags);
void SDL_QuitSubSystem(SDL_InitFlags flags);
const char *SDL_GetError(void);
bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID id, SDL_AudioSpec *spec, int *frames);
SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID id, const SDL_AudioSpec *spec, SDL_AudioStreamCallback cb, void *u);
bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *s);
void SDL_DestroyAudioStream(SDL_AudioStream *s);
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *s);
const char *SDL_GetAudioDeviceName(SDL_AudioDeviceID id);
bool SDL_PutAudioStreamData(SDL_AudioStream *s, const void *data, int len);
