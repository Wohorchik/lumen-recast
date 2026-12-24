// Checks runtime/input_gamepad_sdl.c against the real SDL3 library with SDL virtual gamepads: no controller, no game
// data. Opening, buttons by position, triggers, sticks, rumble, motion sensors, disconnect and hot-plug, and the
// controller family rules.
//   cc -O2 -Wall -I runtime -I <SDL include> tests/input_sdl_virtual_check.c runtime/input_gamepad_sdl.c -L <SDL lib> -lSDL3
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "input.h"
#include "input_gamepad_sdl.h"

static int fails, checks;
#define CHECK(c)                                                                                \
    do {                                                                                        \
        checks++;                                                                               \
        if (!(c)) fails++, fprintf(stderr, "%s:%d: FAILED %s\n", __FILE__, __LINE__, #c);        \
    } while (0)

static void log_line(const char *line) { printf("  log: %s\n", line); }

typedef struct Probe {
    Uint16 low, high, trig_l, trig_r;
    int rumbles, sensors_on;
} Probe;

static bool SDLCALL on_rumble(void *u, Uint16 lo, Uint16 hi) {
    Probe *p = u;
    p->low = lo, p->high = hi, p->rumbles++;
    return true;
}
static bool SDLCALL on_rumble_triggers(void *u, Uint16 l, Uint16 r) {
    Probe *p = u;
    p->trig_l = l, p->trig_r = r;
    return true;
}
static bool SDLCALL on_sensors(void *u, bool on) {
    ((Probe *)u)->sensors_on = on;
    return true;
}

typedef struct Virt { SDL_JoystickID id; SDL_Joystick *joy; Probe probe; } Virt;

static int attach(Virt *v, const char *name, int sensors) {
    static const SDL_VirtualJoystickSensorDesc sens[] = {{SDL_SENSOR_GYRO, 250.0f}, {SDL_SENSOR_ACCEL, 250.0f}};
    memset(&v->probe, 0, sizeof v->probe);
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    d.naxes = SDL_GAMEPAD_AXIS_COUNT;
    d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    d.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1u;
    d.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1u;
    d.name = name;
    d.nsensors = sensors ? 2 : 0;
    d.sensors = sensors ? sens : NULL;
    d.userdata = &v->probe;
    d.Rumble = on_rumble;
    d.RumbleTriggers = on_rumble_triggers;
    d.SetSensorsEnabled = on_sensors;
    v->id = SDL_AttachVirtualJoystick(&d);
    v->joy = v->id ? SDL_OpenJoystick(v->id) : NULL;
    if (!v->joy) fprintf(stderr, "virtual gamepad: %s\n", SDL_GetError());
    return v->joy != NULL;
}

static void detach(Virt *v) {
    SDL_CloseJoystick(v->joy);
    SDL_DetachVirtualJoystick(v->id);
    v->joy = NULL;
}

static uint64_t now_ms = 1000;
static GpState poll_once(void) {
    GpState s;
    now_ms += 2;
    gp_poll(&s, now_ms);
    return s;
}
// Polls until the pad's state shows a change set on the virtual device (SDL applies it at its next update).
static GpState settle(void) {
    GpState s = poll_once();
    s = poll_once();
    return s;
}

static void family_rules(void) {
    const uint8_t xbox[4] = {PAD_LABEL_A, PAD_LABEL_B, PAD_LABEL_X, PAD_LABEL_Y};
    const uint8_t nin[4] = {PAD_LABEL_B, PAD_LABEL_A, PAD_LABEL_Y, PAD_LABEL_X};
    const uint8_t ps[4] = {PAD_LABEL_CROSS, PAD_LABEL_CIRCLE, PAD_LABEL_SQUARE, PAD_LABEL_TRIANGLE};
    const uint8_t none[4] = {0, 0, 0, 0};
    CHECK(gp_family(SDL_GAMEPAD_TYPE_XBOXONE, ps) == GP_FAMILY_XBOX);   // the type wins when SDL knows it
    CHECK(gp_family(SDL_GAMEPAD_TYPE_XBOX360, none) == GP_FAMILY_XBOX);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_PS5, xbox) == GP_FAMILY_PLAYSTATION);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_PS4, none) == GP_FAMILY_PLAYSTATION);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO, xbox) == GP_FAMILY_NINTENDO);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR, none) == GP_FAMILY_NINTENDO);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_GAMECUBE, none) == GP_FAMILY_NINTENDO);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_STEAM, xbox) == GP_FAMILY_STEAM);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_STANDARD, xbox) == GP_FAMILY_XBOX);   // then the labels
    CHECK(gp_family(SDL_GAMEPAD_TYPE_STANDARD, nin) == GP_FAMILY_NINTENDO);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_UNKNOWN, ps) == GP_FAMILY_PLAYSTATION);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_UNKNOWN, none) == GP_FAMILY_GENERIC);
    CHECK(gp_family(SDL_GAMEPAD_TYPE_STANDARD, NULL) == GP_FAMILY_GENERIC);
    CHECK(!strcmp(gp_family_name(GP_FAMILY_PLAYSTATION), "playstation"));
}

int main(void) {
    family_rules();
    gp_set_log(log_line);
    gp_hints();
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    // no pad: a neutral state with a generation
    GpState s = poll_once();
    CHECK(!s.ok && s.generation != 0);
    uint32_t g0 = s.generation;

    Virt a, b, c;
    if (!attach(&a, "Lumen CI pad A", 1)) return 1;
    now_ms += GP_RESCAN_MS;
    s = settle();
    CHECK(s.ok);
    CHECK(s.generation != g0);
    CHECK(s.prof.instance_id == (uint32_t)a.id);
    CHECK(!strcmp(s.prof.name, "Lumen CI pad A"));
    CHECK(s.prof.has_rumble && s.prof.has_gyro && s.prof.has_accel);
    printf("  virtual pad: SDL type %d, family %s, faces %d %d %d %d\n", s.prof.sdl_type, gp_family_name(s.prof.family),
           s.prof.labels[0], s.prof.labels[1], s.prof.labels[2], s.prof.labels[3]);
    CHECK(s.prof.family == gp_family(s.prof.sdl_type, s.prof.labels));
    CHECK(s.prof.east_a == (s.prof.labels[1] == PAD_LABEL_A));
    uint32_t ga = s.generation;

    // face buttons by position, one at a time
    static const struct { SDL_GamepadButton b; int pad; } faces[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, PAD_SOUTH}, {SDL_GAMEPAD_BUTTON_EAST, PAD_EAST}, {SDL_GAMEPAD_BUTTON_WEST, PAD_WEST},
        {SDL_GAMEPAD_BUTTON_NORTH, PAD_NORTH}, {SDL_GAMEPAD_BUTTON_START, PAD_START},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, PAD_DPAD_UP}, {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, PAD_L},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, PAD_RSTICK}, {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, PAD_LPADDLE1}};
    for (size_t i = 0; i < sizeof faces / sizeof *faces; i++) {
        SDL_SetJoystickVirtualButton(a.joy, faces[i].b, true);
        s = settle();
        int only = 1;
        for (int p = 1; p < PAD_COUNT; p++) only &= s.pd[p] == (p == faces[i].pad);
        CHECK(s.ok && only);
        SDL_SetJoystickVirtualButton(a.joy, faces[i].b, false);
        s = settle();
        CHECK(!s.pd[faces[i].pad]);
    }

    // triggers: nothing at rest or below the threshold, pressed past it. A virtual trigger is a joystick axis:
    // SDL_JOYSTICK_AXIS_MIN is released, 0 is half way (about GP_TRIGGER_ON), the maximum fully pressed
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    s = settle();
    CHECK(!s.pd[PAD_ZL] && !s.pd[PAD_ZR]);
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -10000);   // about a third
    s = settle();
    CHECK(!s.pd[PAD_ZL]);
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767);
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);
    s = settle();
    CHECK(s.pd[PAD_ZL] && s.pd[PAD_ZR]);
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);

    // sticks arrive raw, SDL's y downwards
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_LEFTX, 32767);
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_LEFTY, -32768);
    SDL_SetJoystickVirtualAxis(a.joy, SDL_GAMEPAD_AXIS_RIGHTY, 20000);
    s = settle();
    CHECK(s.ax[0] == 32767 && s.ax[1] == -32768 && s.ax[2] == 0 && s.ax[3] == 20000);
    CHECK(!s.pd[PAD_ZL] && !s.pd[PAD_ZR]);

    // rumble reaches the device, both motors; the triggers only when asked
    CHECK(gp_rumble(1000, 50000, 100, 0));
    CHECK(a.probe.rumbles >= 1 && a.probe.low == 1000 && a.probe.high == 50000 && a.probe.trig_r == 0);
    CHECK(gp_rumble(0, 40000, 100, 1));
    CHECK(a.probe.trig_l == 40000 && a.probe.trig_r == 40000);

    // motion: the sensors are switched on for this pad, the sample comes back as sent
    float acc[3], gyro[3];
    uint32_t mg;
    gp_motion_read(acc, gyro, &mg);
    CHECK(a.probe.sensors_on);
    CHECK(mg == ga);
    const float va[3] = {0.5f, 9.81f, -0.25f}, vg[3] = {0.1f, -0.2f, 0.3f};
    SDL_SendJoystickVirtualSensorData(a.joy, SDL_SENSOR_ACCEL, SDL_GetTicksNS(), va, 3);
    SDL_SendJoystickVirtualSensorData(a.joy, SDL_SENSOR_GYRO, SDL_GetTicksNS(), vg, 3);
    settle();
    CHECK(gp_motion_read(acc, gyro, &mg));
    CHECK(acc[0] == va[0] && acc[1] == va[1] && acc[2] == va[2]);
    CHECK(gyro[0] == vg[0] && gyro[1] == vg[1] && gyro[2] == vg[2]);
    const float bad[3] = {0.f / 0.f, 0, 0};   // a NaN sample is dropped
    SDL_SendJoystickVirtualSensorData(a.joy, SDL_SENSOR_GYRO, SDL_GetTicksNS(), bad, 3);
    settle();
    CHECK(!gp_motion_read(acc, gyro, &mg));

    // a second pad does not take over while the first stays
    if (!attach(&b, "Lumen CI pad B", 0)) return 1;
    now_ms += GP_RESCAN_MS * 2;
    s = settle();
    CHECK(s.ok && s.prof.instance_id == (uint32_t)a.id && s.generation == ga);

    // the first goes away with a button held: one neutral poll, a new generation, then pad B without a restart
    SDL_SetJoystickVirtualButton(a.joy, SDL_GAMEPAD_BUTTON_SOUTH, true);
    s = settle();
    CHECK(s.pd[PAD_SOUTH]);
    detach(&a);
    s = poll_once();
    int quiet = 1;
    for (int p = 0; p < PAD_COUNT; p++) quiet &= !s.pd[p];
    quiet &= !s.ax[0] && !s.ax[1] && !s.ax[2] && !s.ax[3];
    CHECK(quiet);
    CHECK(s.generation != ga);
    s = settle();
    CHECK(s.ok && s.prof.instance_id == (uint32_t)b.id);
    CHECK(s.generation != ga);
    CHECK(!s.prof.has_gyro && !s.prof.has_accel);
    CHECK(!s.pd[PAD_SOUTH]);
    CHECK(!gp_motion_read(acc, gyro, &mg) && mg == s.generation);   // pad B has no sensors
    uint32_t gb = s.generation;

    // the last pad goes: neutral, rumble refused, then a pad plugged in later is found at the next scan
    detach(&b);
    s = settle();
    CHECK(!s.ok && s.generation != gb && !s.prof.instance_id && !s.prof.name[0]);
    CHECK(!gp_rumble(100, 100, 10, 0));
    if (!attach(&c, "Lumen CI pad C", 1)) return 1;
    s = settle();   // within GP_RESCAN_MS of the last scan: not opened yet
    now_ms += GP_RESCAN_MS;
    s = settle();
    CHECK(s.ok && s.prof.instance_id == (uint32_t)c.id);
    gp_motion_read(acc, gyro, &mg);
    CHECK(c.probe.sensors_on);   // the sensors are set up again for the new pad

    gp_close();
    s = poll_once();   // closed by hand: the next poll opens the pad again after the scan interval
    detach(&c);
    gp_close();
    SDL_Quit();
    if (fails) {
        fprintf(stderr, "input sdl virtual: %d of %d checks failed\n", fails, checks);
        return 1;
    }
    printf("input sdl virtual: %d checks passed\n", checks);
    return 0;
}
