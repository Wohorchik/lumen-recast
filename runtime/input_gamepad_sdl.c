// The SDL3 gamepad in use (input_gamepad_sdl.h). One pad at a time: the first connected gamepad SDL lists, kept while
// it stays connected. A disconnect closes it (its rumble stopped first), publishes a neutral state and changes the
// generation; the next scan opens the next pad without a restart. The caller serializes every call (input.c sdl_lock).
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "input.h"
#include "input_gamepad_sdl.h"

static SDL_Gamepad *pad;
static GpProfile prof;
static uint32_t generation = 1;
static uint64_t next_scan;
static int scanned;
static uint32_t sensor_gen;      // the generation whose sensors were set up
static int sensor_ok;
static void (*log_fn)(const char *line);

void gp_set_log(void (*log)(const char *line)) { log_fn = log; }

static void say(const char *fmt, ...) {
    if (!log_fn) return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    log_fn(line);
}

void gp_hints(void) {
    // SDL drops every gamepad event while one of its windows exists without the keyboard focus (alt-tab, a click on
    // another monitor, the Windows software-keyboard dialog): a connected PS4 pad then looks alive but never answers,
    // and a button held at that moment stays stuck. The game keeps reading the pad in the background.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    // The PS4 pad is read by SDL's HIDAPI driver alone: the logs show it dropping and coming back mid-game ("gamepad
    // disconnected" then the same pad again) while the RawInput and WGI drivers may enumerate the same device too.
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
}

int gp_family(int sdl_type, const uint8_t labels[4]) {
    switch (sdl_type) {
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE: return GP_FAMILY_XBOX;
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5: return GP_FAMILY_PLAYSTATION;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
    case SDL_GAMEPAD_TYPE_GAMECUBE: return GP_FAMILY_NINTENDO;
    case SDL_GAMEPAD_TYPE_STEAM: return GP_FAMILY_STEAM;
    default: break;
    }
    if (!labels) return GP_FAMILY_GENERIC;
    for (int i = 0; i < 4; i++)
        if (labels[i] >= PAD_LABEL_CROSS && labels[i] <= PAD_LABEL_TRIANGLE) return GP_FAMILY_PLAYSTATION;
    if (labels[1] == PAD_LABEL_A) return GP_FAMILY_NINTENDO;
    if (labels[0] == PAD_LABEL_A) return GP_FAMILY_XBOX;
    return GP_FAMILY_GENERIC;
}

const char *gp_family_name(int family) {
    static const char *const names[] = {"none", "xbox", "playstation", "nintendo", "steam", "generic"};
    return family >= 0 && family <= GP_FAMILY_GENERIC ? names[family] : "?";
}

// SDL buttons of the gamepad inputs (input_map.h PAD_*), by position; PAD_ZL and PAD_ZR are the triggers (axes).
static const SDL_GamepadButton pad_sdl[PAD_COUNT] = {
    [PAD_SOUTH] = SDL_GAMEPAD_BUTTON_SOUTH, [PAD_EAST] = SDL_GAMEPAD_BUTTON_EAST, [PAD_WEST] = SDL_GAMEPAD_BUTTON_WEST,
    [PAD_NORTH] = SDL_GAMEPAD_BUTTON_NORTH, [PAD_LSTICK] = SDL_GAMEPAD_BUTTON_LEFT_STICK,
    [PAD_RSTICK] = SDL_GAMEPAD_BUTTON_RIGHT_STICK, [PAD_L] = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
    [PAD_R] = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, [PAD_START] = SDL_GAMEPAD_BUTTON_START, [PAD_BACK] = SDL_GAMEPAD_BUTTON_BACK,
    [PAD_DPAD_LEFT] = SDL_GAMEPAD_BUTTON_DPAD_LEFT, [PAD_DPAD_UP] = SDL_GAMEPAD_BUTTON_DPAD_UP,
    [PAD_DPAD_RIGHT] = SDL_GAMEPAD_BUTTON_DPAD_RIGHT, [PAD_DPAD_DOWN] = SDL_GAMEPAD_BUTTON_DPAD_DOWN,
    [PAD_LPADDLE1] = SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, [PAD_RPADDLE1] = SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1,
    [PAD_LPADDLE2] = SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, [PAD_RPADDLE2] = SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2,
};

static uint8_t label_of(SDL_GamepadButtonLabel lb) {
    switch (lb) {
    case SDL_GAMEPAD_BUTTON_LABEL_A: return PAD_LABEL_A;
    case SDL_GAMEPAD_BUTTON_LABEL_B: return PAD_LABEL_B;
    case SDL_GAMEPAD_BUTTON_LABEL_X: return PAD_LABEL_X;
    case SDL_GAMEPAD_BUTTON_LABEL_Y: return PAD_LABEL_Y;
    case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return PAD_LABEL_CROSS;
    case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return PAD_LABEL_CIRCLE;
    case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return PAD_LABEL_SQUARE;
    case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return PAD_LABEL_TRIANGLE;
    default: return PAD_LABEL_NONE;
    }
}

void gp_close(void) {
    if (!pad) return;
    if (prof.has_rumble) SDL_RumbleGamepad(pad, 0, 0, 0);   // best effort: a pad that went away does not answer
    SDL_RumbleGamepadTriggers(pad, 0, 0, 0);
    SDL_CloseGamepad(pad);
    pad = NULL;
    memset(&prof, 0, sizeof prof);
    sensor_ok = 0;
    generation++;
}

static void open_first(void) {
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n && !pad; i++) pad = SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
    if (!pad) return;
    generation++;
    memset(&prof, 0, sizeof prof);
    prof.instance_id = (uint32_t)SDL_GetGamepadID(pad);
    prof.sdl_type = (int)SDL_GetGamepadType(pad);
    prof.vendor = SDL_GetGamepadVendor(pad);
    prof.product = SDL_GetGamepadProduct(pad);
    prof.has_rumble = SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
    prof.has_gyro = SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO);
    prof.has_accel = SDL_GamepadHasSensor(pad, SDL_SENSOR_ACCEL);
    for (int i = 0; i < 4; i++) prof.labels[i] = label_of(SDL_GetGamepadButtonLabel(pad, pad_sdl[PAD_SOUTH + i]));
    prof.east_a = prof.labels[1] == PAD_LABEL_A;
    prof.family = gp_family(prof.sdl_type, prof.labels);
    const char *name = SDL_GetGamepadName(pad);
    snprintf(prof.name, sizeof prof.name, "%s", name ? name : "gamepad");
    static const char *const lnames[] = {"-", "A", "B", "X", "Y", "Cross", "Circle", "Square", "Triangle"};
    say("gamepad \"%s\" (%s, SDL type %d, %04x:%04x, faces %s %s %s %s, %s, %s, generation %u)", prof.name,
        gp_family_name(prof.family), prof.sdl_type, prof.vendor, prof.product, lnames[prof.labels[0]],
        lnames[prof.labels[1]], lnames[prof.labels[2]], lnames[prof.labels[3]], prof.has_rumble ? "rumble" : "no rumble",
        prof.has_gyro && prof.has_accel ? "gyro and accelerometer" : "no motion sensors", generation);
}

void gp_poll(GpState *out, uint64_t now_ms) {
    memset(out, 0, sizeof *out);
    if (pad && !SDL_GamepadConnected(pad)) {
        say("gamepad \"%s\" disconnected", prof.name);
        gp_close();
        next_scan = 0;   // look for the next pad at once
    }
    if (!pad && (!scanned || now_ms >= next_scan)) {
        scanned = 1;
        next_scan = now_ms + GP_RESCAN_MS;
        open_first();
    }
    SDL_UpdateGamepads();
    out->generation = generation;
    if (!pad || !SDL_GamepadConnected(pad)) return;   // nothing of a pad that went away is read
    out->ok = 1;
    out->prof = prof;
    for (int p = PAD_SOUTH; p < PAD_ZL; p++) out->pd[p] = SDL_GetGamepadButton(pad, pad_sdl[p]);
    out->pd[PAD_ZL] = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > GP_TRIGGER_ON;
    out->pd[PAD_ZR] = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > GP_TRIGGER_ON;
    for (int p = PAD_ZR + 1; p < PAD_COUNT; p++) out->pd[p] = SDL_GetGamepadButton(pad, pad_sdl[p]);   // false without paddles
    out->ax[0] = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    out->ax[1] = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
    out->ax[2] = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
    out->ax[3] = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
}

int gp_rumble(uint16_t low, uint16_t high, uint32_t ms, int triggers) {
    if (!pad || !prof.has_rumble || !SDL_GamepadConnected(pad)) return 0;
    int ok = SDL_RumbleGamepad(pad, low, high, ms);
    if (triggers) SDL_RumbleGamepadTriggers(pad, high, high, ms);   // unsupported pads return false: ignored
    return ok;
}

int gp_motion_read(float acc[3], float gyro[3], uint32_t *gen) {
    *gen = generation;
    if (!pad || !SDL_GamepadConnected(pad)) return 0;
    if (sensor_gen != generation) {
        sensor_gen = generation;
        // Nothing drains the SDL event queue: no event per sample (the data still updates, SDL_SendJoystickSensor)
        SDL_SetEventEnabled(SDL_EVENT_GAMEPAD_SENSOR_UPDATE, false);
        sensor_ok = prof.has_gyro && prof.has_accel && SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, true) &&
                    SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_ACCEL, true);
        if (sensor_ok)
            say("motion sensors on (gyro %.0f Hz, accelerometer %.0f Hz)",
                (double)SDL_GetGamepadSensorDataRate(pad, SDL_SENSOR_GYRO),
                (double)SDL_GetGamepadSensorDataRate(pad, SDL_SENSOR_ACCEL));
        else
            say("\"%s\" has no gyro and accelerometer: the six-axis sensor reads a controller at rest", prof.name);
    }
    if (!sensor_ok || !SDL_GetGamepadSensorData(pad, SDL_SENSOR_ACCEL, acc, 3) ||
        !SDL_GetGamepadSensorData(pad, SDL_SENSOR_GYRO, gyro, 3))
        return 0;
    for (int i = 0; i < 3; i++)   // a NaN or infinite sample never reaches the fusion
        if (!(acc[i] == acc[i]) || !(gyro[i] == gyro[i]) || acc[i] > 1e6f || acc[i] < -1e6f || gyro[i] > 1e6f ||
            gyro[i] < -1e6f)
            return 0;
    return 1;
}
