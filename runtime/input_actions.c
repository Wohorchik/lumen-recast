// Physical inputs to Switch actions (input_actions.h). Pure.
#include <string.h>

#include "input_actions.h"

// The stick (x, y) is replaced by (kx, ky) when that is the longer deflection.
static void pick(int32_t s[2], int32_t kx, int32_t ky) {
    int64_t a = (int64_t)s[0] * s[0] + (int64_t)s[1] * s[1], b = (int64_t)kx * kx + (int64_t)ky * ky;
    if (b > a) s[0] = kx, s[1] = ky;
}

void input_actions_resolve(const InputMap *map, const InputPhysicalState *src, int layout, InputActionState *out) {
    memset(out, 0, sizeof *out);
    if (layout < 0 || layout >= PAD_LAYOUT_COUNT) layout = PAD_LAYOUT_XBOX;
    if (src->pad_connected) {
        out->buttons |= input_map_pad_buttons_in(map, src->pad, layout);
        // SDL's y grows downwards, the Switch's upwards
        input_pad_stick(src->pad_axes[0], -(int32_t)src->pad_axes[1], src->pad_dead[0], out->sl);
        input_pad_stick(src->pad_axes[2], -(int32_t)src->pad_axes[3], src->pad_dead[1], out->sr);
        input_pad_stick_end(out->sr);
    }
    if (!src->keys_on) return;
    out->buttons |= input_map_buttons_in(map, src->keys);
    int walk = src->walk_key > KEY_NONE && src->walk_key < KEY_COUNT && src->keys[src->walk_key];
    int32_t k[2];
    for (int s = 0; s < 2; s++) {
        input_map_stick_in(map, src->keys, s, k);
        if (walk) k[0] = (int32_t)(k[0] * src->walk_scale), k[1] = (int32_t)(k[1] * src->walk_scale);
        pick(s ? out->sr : out->sl, k[0], k[1]);
    }
    pick(out->sr, src->mouse_stick[0], src->mouse_stick[1]);
    out->shake_held = (uint8_t)input_map_held_in(map, src->keys, B_SHAKE);
}
