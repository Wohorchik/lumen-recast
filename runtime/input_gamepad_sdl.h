// The SDL3 gamepad in use: opening, hot-plug, reading by position, rumble and the motion sensors
// (input_gamepad_sdl.c). It has no setting, log or game dependency, so tests/input_sdl_virtual_check.c drives it with
// SDL virtual gamepads. input.c owns the threads and the locks: every gp_* call that touches SDL must come from one
// thread at a time (input.c holds sdl_lock); gp_family is pure. This header does not include SDL.
#pragma once
#include <stdint.h>

#include "input_map.h"

// Controller families: which prompts fit the pad, never how its buttons map (that is the layout, by the face labels).
// A Steam Deck under Steam Input often shows up as an Xbox pad: the family follows what SDL reports, not the name.
enum { GP_FAMILY_NONE, GP_FAMILY_XBOX, GP_FAMILY_PLAYSTATION, GP_FAMILY_NINTENDO, GP_FAMILY_STEAM, GP_FAMILY_GENERIC };

// The open gamepad as SDL describes it. labels are PAD_LABEL_* (input.h) of the south, east, west and north buttons.
typedef struct GpProfile {
    uint32_t instance_id;          // SDL_JoystickID, 0 without a gamepad
    int sdl_type;                  // SDL_GamepadType as a number
    int family;                    // GP_FAMILY_*
    uint16_t vendor, product;      // USB ids, 0 when SDL does not know them
    uint8_t has_rumble, has_gyro, has_accel;
    uint8_t east_a;                // the east face button is labelled A (Nintendo layout under pad_layout = auto)
    uint8_t labels[4];
    char name[96];
} GpProfile;

// One read. generation changes each time a gamepad is opened or closed (never 0 once the first scan ran), so a reader
// sees a pad swap even when the old and the new pad press the same buttons; everything else is zero without a pad.
typedef struct GpState {
    int ok;                        // a gamepad is open and connected: pd and ax count
    uint32_t generation;
    uint8_t pd[PAD_COUNT];         // PAD_* held by position; PAD_ZL, PAD_ZR past the trigger threshold
    int16_t ax[4];                 // left x, left y, right x, right y as SDL reports them (y grows downwards)
    GpProfile prof;
} GpState;

enum { GP_TRIGGER_ON = 16384, GP_RESCAN_MS = 250 };

// The family for an SDL_GamepadType value and the face labels (south, east, west, north). The type decides when SDL
// knows it; else the labels: Cross/Circle/Square/Triangle PlayStation, east A Nintendo, south A Xbox, others generic.
int gp_family(int sdl_type, const uint8_t labels[4]);
const char *gp_family_name(int family);

// Log lines of the module ("input: ..." without the prefix); none until set.
void gp_set_log(void (*log)(const char *line));

// SDL hints the module needs (background events, one driver per pad); call before SDL_Init(SDL_INIT_GAMEPAD).
void gp_hints(void);

// Reads the pad: when none is open (or it went away, which closes it and stops its rumble), scans at most every
// GP_RESCAN_MS of now_ms; lets SDL update its devices; fills *out. The first connected gamepad SDL lists is taken and
// kept while it stays connected: a second pad does not take over.
void gp_poll(GpState *out, uint64_t now_ms);
// Rumble on the open pad, low (heavy) and high (light) motor 0..65535 for ms; with triggers the impulse triggers get
// high too (ignored by pads without them). 0 when no pad with rumble is open.
int gp_rumble(uint16_t low, uint16_t high, uint32_t ms, int triggers);
// The newest accelerometer (m/s^2) and gyro (rad/s) sample of the open pad in SDL's axes. The sensors are switched on
// once per opened pad; 0 without a pad that has both, or when a read fails. *generation: the pad the sample is from.
int gp_motion_read(float acc[3], float gyro[3], uint32_t *generation);
// Closes the open pad (rumble stopped first), as a disconnect does.
void gp_close(void);
