// The physical inputs of one poll (keys and mouse buttons, the gamepad by position, its raw sticks, the mouse's stick)
// resolved to Switch buttons and sticks through a binding table. Pure: no SDL, Win32, cfg, clock or global input_map,
// so tests/input_actions_check.c checks it without a device. input.c poll_merged gathers the state (focus, capture and
// the mouse-button rules stay there) and applies script, recording, menu and overlay gates and the shake key after it.
#pragma once
#include <stdint.h>

#include "input_map.h"

typedef struct InputPhysicalState {
    uint8_t keys_on;                // the keyboard and mouse count (the game window is in front)
    uint8_t keys[KEY_COUNT];        // KEY_* held, mouse buttons included, after the capture rules
    int32_t mouse_stick[2];         // the mouse as a right stick (input_mouse_stick), up +y; 0 0 when unused
    int walk_key;                   // KEY_* that scales the keyboard's sticks while held, KEY_NONE off
    float walk_scale;               // ... by this factor
    uint8_t pad_connected;          // a gamepad is open: pad and pad_axes count
    uint8_t pad[PAD_COUNT];         // PAD_* held, by position; PAD_ZL / PAD_ZR past the trigger threshold
    int16_t pad_axes[4];            // left x, left y, right x, right y as SDL reports them (y grows downwards)
    float pad_dead[2];              // dead zone of the left and right stick (input_pad_deadzone)
} InputPhysicalState;

typedef struct InputActionState {
    uint64_t buttons;               // Switch button bits 0..15 (input.h)
    int32_t sl[2], sr[2];           // sticks -32767..32767, up +y
    uint8_t shake_held;             // a key bound to B_SHAKE is held (input.c shake_stick swings the right stick)
} InputActionState;

// Buttons of every source are ORed. Each stick takes the source with the longest deflection, in the order gamepad,
// keyboard (scaled while the walk key is held), mouse; on a tie the earlier source keeps it, and the axes of one
// source are never mixed with another's. layout is PAD_LAYOUT_* for the gamepad table.
void input_actions_resolve(const InputMap *map, const InputPhysicalState *src, int layout, InputActionState *out);
