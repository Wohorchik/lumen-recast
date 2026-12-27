// SDL3 gamepad for the remapping rows (pad_capture.hpp), loaded at run time: LumenRecast.exe starts without SDL3.dll.
#include "pad_capture.hpp"

#include <windows.h>

#include <SDL3/SDL.h>

#include "lang.hpp"

#define SDL_FN(name) static decltype(&name) p_##name
SDL_FN(SDL_Init);
SDL_FN(SDL_Quit);
SDL_FN(SDL_SetHint);
SDL_FN(SDL_GetError);
SDL_FN(SDL_GetGamepads);
SDL_FN(SDL_OpenGamepad);
SDL_FN(SDL_CloseGamepad);
SDL_FN(SDL_GamepadConnected);
SDL_FN(SDL_UpdateGamepads);
SDL_FN(SDL_GetGamepadButton);
SDL_FN(SDL_GetGamepadAxis);
SDL_FN(SDL_GetGamepadName);
SDL_FN(SDL_GetGamepadButtonLabel);
SDL_FN(SDL_free);

static HMODULE g_dll;
static int g_state;   // 0 not tried, 1 running, -1 failed
static std::string g_why;
static SDL_Gamepad *g_pad;
static ULONGLONG g_next_scan;

// SDL buttons of the PAD_* inputs by position (the same table as runtime/input_gamepad_sdl.c); triggers are axes.
static const SDL_GamepadButton kButtons[PAD_COUNT] = {
    SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
    SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
    SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_START,
    SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
    SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_BUTTON_INVALID,
    SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2,
    SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2};
static_assert(PAD_ZL == 15 && PAD_ZR == 16 && PAD_COUNT == 21, "kButtons follows input_map.h PAD_*");

template <class T> static bool load(T *fn, const char *name) {
    *fn = reinterpret_cast<T>(reinterpret_cast<void *>(GetProcAddress(g_dll, name)));
    return *fn != nullptr;
}

bool padcap_start(const std::wstring *dirs, int n, std::string *why) {
    if (g_state) {
        *why = g_why;
        return g_state > 0;
    }
    g_state = -1;
    for (int i = 0; i < n && !g_dll; i++)
        if (!dirs[i].empty()) g_dll = LoadLibraryExW((dirs[i] + L"\\SDL3.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_dll) g_dll = LoadLibraryW(L"SDL3.dll");
    if (!g_dll) {
        *why = g_why = tr("нет SDL3.dll рядом с игрой", "no SDL3.dll next to the game");
        return false;
    }
#define L(name) load(&p_##name, #name)
    if (!(L(SDL_Init) && L(SDL_Quit) && L(SDL_SetHint) && L(SDL_GetError) && L(SDL_GetGamepads) && L(SDL_OpenGamepad) &&
          L(SDL_CloseGamepad) && L(SDL_GamepadConnected) && L(SDL_UpdateGamepads) && L(SDL_GetGamepadButton) &&
          L(SDL_GetGamepadAxis) && L(SDL_GetGamepadName) && L(SDL_GetGamepadButtonLabel) && L(SDL_free))) {
        *why = g_why = tr("SDL3.dll другой версии", "SDL3.dll is a different version");
        return false;
    }
#undef L
    // The same hints as the game (runtime/input_gamepad_sdl.c gp_hints): pads answer while the window is in the
    // background, and one driver per pad, so a pad shows up once.
    p_SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    p_SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
    p_SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    p_SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
    if (!p_SDL_Init(SDL_INIT_GAMEPAD)) {
        *why = g_why = std::string("SDL: ") + p_SDL_GetError();
        return false;
    }
    g_state = 1;
    g_why.clear();
    why->clear();
    return true;
}

void padcap_poll(PadView *v) {
    *v = PadView();
    if (g_state <= 0) return;
    v->sdl = true;
    if (g_pad && !p_SDL_GamepadConnected(g_pad)) p_SDL_CloseGamepad(g_pad), g_pad = nullptr;
    if (!g_pad && GetTickCount64() >= g_next_scan) {
        g_next_scan = GetTickCount64() + 250;
        int n = 0;
        SDL_JoystickID *ids = p_SDL_GetGamepads(&n);
        for (int i = 0; ids && i < n && !g_pad; i++) g_pad = p_SDL_OpenGamepad(ids[i]);
        p_SDL_free(ids);
    }
    p_SDL_UpdateGamepads();
    if (!g_pad || !p_SDL_GamepadConnected(g_pad)) return;
    v->connected = true;
    const char *name = p_SDL_GetGamepadName(g_pad);
    v->name = name ? name : tr("геймпад", "gamepad");
    v->east_a = p_SDL_GetGamepadButtonLabel(g_pad, SDL_GAMEPAD_BUTTON_EAST) == SDL_GAMEPAD_BUTTON_LABEL_A;
    for (int p = PAD_SOUTH; p < PAD_COUNT; p++)
        if (kButtons[p] != SDL_GAMEPAD_BUTTON_INVALID) v->down[p] = p_SDL_GetGamepadButton(g_pad, kButtons[p]);
    v->down[PAD_ZL] = p_SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16384;
    v->down[PAD_ZR] = p_SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16384;
}

void padcap_stop() {
    if (g_state > 0) {
        if (g_pad) p_SDL_CloseGamepad(g_pad), g_pad = nullptr;
        p_SDL_Quit();
    }
    g_state = 0;
}
