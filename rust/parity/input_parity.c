// PARITY old=runtime/input_map.c,runtime/input_actions.c rename=input_map,input_map_reset,input_action_name,input_key_name,input_pad_name,input_map_bind,input_map_configure,input_pad_layout_pick,input_pad_pause_gate,input_places_wanted,input_prompts_pick,input_prompts_folder,input_map_pad_buttons,input_prompts_style,input_map_buttons,input_map_held,input_map_stick,input_mouse_stick,input_pad_stick,input_pad_stick_end,input_mouse_flick_feed,input_mouse_flick_stick,input_pad_deadzone,input_stick_percent,input_map_pad_buttons_in,input_map_buttons_in,input_map_held_in,input_map_stick_in,input_map_keys_of,input_map_pads_of,input_map_set_key,input_map_set_pad,input_map_line,input_menu_gate,input_overlay_gate,input_actions_resolve lib=lumen_rt
// The bindings and the input math: the C functions against the Rust ones on random settings, edits, held inputs,
// sticks and mouse movements. The variable input_map is one of the renamed names.
//   input_parity [rounds] [seed]; exit 1 on the first difference.
//
// Left out, because the C code's behaviour there is undefined or no answer to keep (Rust's own is checked instead):
//   - an action, slot, key, pad or layout that is none, given to the edits: C indexes or shifts by it. Rust changes
//     nothing and answers -1 (0 for a list or a mask);
//   - a mouse displacement of -2^31, which C negates as an int, and a time or sensitivity so extreme that the stick is
//     no number, which lrint turns into another int on every system. Rust answers 0;
//   - a gamepad dead zone below 0 or of all the travel (input_pad_deadzone gives 0 to half): it may divide 0 by 0, which
//     C takes for a stick in the right upper corner. Rust answers 0 there;
//   - a walk scale that takes a stick past an int, and a mouse stick of -2^31 on both axes.
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input_actions.h"
#include "input_map.h"

// input.h, whose two gates input_map.c holds
int input_menu_gate(int *held, int menu_open, uint64_t *buttons, int32_t sticks[4]);
int input_overlay_gate(int *held, uint64_t *buttons);

extern InputMap old_input_map;
void old_input_map_reset(void);
const char *old_input_action_name(int action);
const char *old_input_key_name(int key);
const char *old_input_pad_name(int pad);
int old_input_map_bind(const char *button, const char *list);
void old_input_map_configure(void);
int old_input_pad_layout_pick(const char *setting, int east_labelled_a);
void old_input_pad_pause_gate(int paused, uint8_t *down, uint8_t *held, int n);
int old_input_places_wanted(const char *pad_layout, int auto_prompts);
int old_input_prompts_pick(const char *prompts, const char *pad_layout);
const char *old_input_prompts_folder(int prompts, const char *pad_layout);
uint64_t old_input_map_pad_buttons(const uint8_t *down, int layout);
const char *old_input_prompts_style(int prompts, int layout, int family, int south_a);
uint64_t old_input_map_buttons(const uint8_t *down);
int old_input_map_held(const uint8_t *down, int action);
void old_input_map_stick(const uint8_t *down, int stick, int32_t out[2]);
void old_input_mouse_stick(int32_t dx, int32_t dy, double dt_s, float sens, int32_t out[2]);
void old_input_pad_stick(int32_t x, int32_t y, float dead, int32_t out[2]);
void old_input_pad_stick_end(int32_t s[2]);
void old_input_mouse_flick_feed(InputMouseFlick *f, int32_t dx, int32_t dy, uint64_t now_ns, int threshold, int on);
int old_input_mouse_flick_stick(const InputMouseFlick *f, uint64_t now_ns, int32_t out[2]);
float old_input_pad_deadzone(int stick);
double old_input_stick_percent(int32_t x, int32_t y);
uint64_t old_input_map_pad_buttons_in(const InputMap *m, const uint8_t *down, int layout);
uint64_t old_input_map_buttons_in(const InputMap *m, const uint8_t *down);
int old_input_map_held_in(const InputMap *m, const uint8_t *down, int action);
void old_input_map_stick_in(const InputMap *m, const uint8_t *down, int stick, int32_t out[2]);
int old_input_map_keys_of(const InputMap *m, int action, uint8_t *out, int max);
int old_input_map_pads_of(const InputMap *m, int action, int layout, uint8_t *out, int max);
int old_input_map_set_key(InputMap *m, int action, int slot, int key);
int old_input_map_set_pad(InputMap *m, int action, int layout, int pad);
void old_input_map_line(const InputMap *m, int action, char *out, size_t n);
int old_input_menu_gate(int *held, int menu_open, uint64_t *buttons, int32_t sticks[4]);
int old_input_overlay_gate(int *held, uint64_t *buttons);
void old_input_actions_resolve(const InputMap *map, const InputPhysicalState *src, int layout, InputActionState *out);

static uint64_t seed, rs;
static long round_no;

static uint32_t rnd(void) {   // splitmix64
    uint64_t z = rs += 0x9E3779B97F4A7C15ull;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ z >> 27) * 0x94D049BB133111EBull;
    return (uint32_t)(z >> 32);
}
static uint32_t below(uint32_t n) { return (uint32_t)((uint64_t)rnd() * n >> 32); }
static int one_in(uint32_t n) { return !below(n); }
static int range(int a, int b) { return a + (int)below((uint32_t)(b - a + 1)); }

// ---- what input_map.c takes from its host: the settings of this round and a log of each side's own

static char set_value[ACTION_COUNT][700];   // "" is a setting that is empty, set_there one that is there at all
static uint8_t set_there[ACTION_COUNT];
static const char *dead_value[3];
static double dead_number[3];
static const char *const dead_name[3] = {"TOTK_LSTICK_DEADZONE", "TOTK_RSTICK_DEADZONE", "TOTK_STICK_DEADZONE"};
static char log_of[2][40000];
static size_t log_n[2];
static int side;   // 0 the C code runs, 1 Rust

static void note(const char *s) {
    size_t n = strlen(s), room = sizeof log_of[0] - log_n[side] - 1;
    if (n > room) n = room;
    memcpy(log_of[side] + log_n[side], s, n);
    log_of[side][log_n[side] += n] = 0;
}

void rt_log(const char *fmt, ...) {
    static char line[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    note(line), note("\n");
}

const char *cfg_get(const char *name) {
    note("get "), note(name), note("\n");
    for (int i = 0; i < 3; i++)
        if (!strcmp(name, dead_name[i])) return dead_value[i];
    for (int a = 0; a < ACTION_COUNT; a++)
        if (!strncmp(name, "TOTK_BIND_", 10) && !strcmp(name + 10, input_action_name(a)))
            return set_there[a] ? set_value[a] : NULL;
    return NULL;
}

double cfg_double(const char *name) {
    note("double "), note(name), note("\n");
    for (int i = 0; i < 3; i++)
        if (!strcmp(name, dead_name[i])) return dead_number[i];
    return -1;
}

static void fail(const char *what) {
    printf("input_parity: DIFFERENCE in %s: round %ld, seed %llu\n", what, round_no, (unsigned long long)seed);
    if (strcmp(log_of[0], log_of[1])) printf("---- C's log\n%s---- Rust's log\n%s", log_of[0], log_of[1]);
    exit(1);
}
static void same(int64_t c, int64_t r, const char *what) {
    if (c == r) return;
    printf("C %lld, Rust %lld\n", (long long)c, (long long)r);
    fail(what);
}
// C first, then Rust, each with its own log.
#define BOTH(c, r) do { log_n[0] = log_n[1] = 0, log_of[0][0] = log_of[1][0] = 0; side = 0; c; side = 1; r; \
    if (strcmp(log_of[0], log_of[1])) fail("the log of " #r); } while (0)

static void same_text(const char *c, const char *r, const char *what) {
    if (!c != !r || (c && strcmp(c, r))) {
        printf("C \"%s\", Rust \"%s\"\n", c ? c : "(NULL)", r ? r : "(NULL)");
        fail(what);
    }
}
static void same_map(const InputMap *c, const InputMap *r, const char *what) {
    if (memcmp(c, r, sizeof *c)) fail(what);
}

// ---- strings

static void put_case(char *out, const char *s) {   // s in any case
    int how = range(0, 3);
    for (; *s; s++) {
        int up = *s >= 'a' && *s <= 'z' && (how == 1 || (how == 2 && one_in(2)));
        int down = *s >= 'A' && *s <= 'Z' && (how == 1 || (how == 2 && one_in(2)));
        *out++ = (char)(up ? *s - 32 : down ? *s + 32 : *s);
    }
    *out = 0;
}

static const char *space(void) {
    static const char *const s[] = {"", "", "", " ", "  ", "\t", "\r", " \r"};
    return s[below(8)];
}

// One entry of a bind_ line: mostly good, sometimes something near it.
static void entry(char *out, size_t n) {
    static const char *const odd[] = {
        "", " ", "none", "None", "key:", "pad:", "key", "pad", "key:nokey", "pad:a", "key:south", "keys:a", "ke",
        "none none", "key:default", "pad:default", "KEY:DEFAULT",
        "pad:\xd1\x8f", "\xff", "key:%s%n", "\r", "key:default pad:default",
        "key:key:a", "mouse_l", "pad:zlx", "key:f1", "key:f8", "nonee", "key:\tnone", "pad: default"};
    char name[64];
    const char *k = one_in(6) ? "none" : one_in(3) ? input_pad_name(range(1, PAD_COUNT - 1)) : NULL;
    if (one_in(5)) {
        snprintf(out, n, "%s", odd[below(sizeof odd / sizeof *odd)]);
        return;
    }
    int pad = k != NULL;
    put_case(name, pad ? k : input_key_name(range(1, KEY_COUNT - 1)));
    if (one_in(6)) strcpy(name, "default");
    if (pad && !strcasecmp(name, "none")) snprintf(out, n, "%s%s%s", space(), name, space());
    else {
        const char *kind = pad ? one_in(4) ? "PAD:" : "pad:" : one_in(4) ? "Key:" : "key:";
        snprintf(out, n, "%s%s%s%s%s", space(), kind, space(), name, space());
    }
}

static void some_line(char *out, size_t n) {
    int entries = one_in(12) ? range(10, 60) : range(0, 4);   // a long one is cut at 255 bytes
    size_t len = 0;
    out[0] = 0;
    for (int i = 0; i < entries && len + 80 < n; i++) {
        char e[80];
        entry(e, sizeof e);
        len += (size_t)snprintf(out + len, n - len, "%s%s", i ? one_in(12) ? ",," : "," : "", e);
    }
}

// ---- tables

static long lines_applied, lines_refused, moved, edits, cut_lines, flicks, feeds, fits, polls;
static InputMap mc, mr;   // the same table on each side

static void same_lists(const char *what) {
    for (int a = -1; a <= ACTION_COUNT; a++) {
        uint8_t c[100], r[100];
        int max = one_in(6) ? range(-1, 3) : INPUT_BINDING_MAX;
        memset(c, 0xEE, sizeof c), memset(r, 0xEE, sizeof r);
        same(old_input_map_keys_of(&mc, a, c, max), input_map_keys_of(&mr, a, r, max), what);
        if (memcmp(c, r, sizeof c)) fail(what);
        for (int l = 0; l < PAD_LAYOUT_COUNT; l++) {
            memset(c, 0xEE, sizeof c), memset(r, 0xEE, sizeof r);
            max = one_in(6) ? range(-1, 3) : INPUT_PAD_BINDING_MAX;
            same(old_input_map_pads_of(&mc, a, l, c, max), input_map_pads_of(&mr, a, l, r, max), what);
            if (memcmp(c, r, sizeof c)) fail(what);
        }
    }
}

// Every action's line by both, which become the settings.
static void lines_to_settings(void) {
    for (int a = 0; a < ACTION_COUNT; a++) {
        char c[700], r[700];
        size_t n = one_in(8) ? 1 + below(30) : one_in(2) ? 256 : sizeof c;
        memset(c, 0x55, sizeof c), memset(r, 0x55, sizeof r);
        old_input_map_line(&mc, a, c, n), input_map_line(&mr, a, r, n);
        same_text(c, r, "input_map_line");
        for (size_t i = n; i < sizeof r; i++)
            if (r[i] != 0x55) fail("the room of input_map_line");
        cut_lines += strlen(c) + 1 == n;
        strcpy(set_value[a], c);
        set_there[a] = c[0] != 0 || one_in(3);
    }
}

static void configure(void) {
    BOTH(old_input_map_configure(), input_map_configure());
    same_map(&old_input_map, &input_map, "input_map_configure");
}

static void some_down(uint8_t *down, int n) {
    uint32_t density = one_in(4) ? 1 : 2 + below(20);
    for (int i = 0; i < n; i++) down[i] = one_in(density) ? (uint8_t)(1 + below(255)) : 0;
}

static void lookups(void) {
    uint8_t keys[KEY_COUNT], pads[PAD_COUNT];
    int32_t c[2], r[2];
    some_down(keys, KEY_COUNT), some_down(pads, PAD_COUNT);
    same(old_input_map_buttons(keys), input_map_buttons(keys), "input_map_buttons");
    same(old_input_map_buttons_in(&mc, keys), input_map_buttons_in(&mr, keys), "input_map_buttons_in");
    for (int l = 0; l < PAD_LAYOUT_COUNT; l++) {
        same(old_input_map_pad_buttons(pads, l), input_map_pad_buttons(pads, l), "input_map_pad_buttons");
        same(old_input_map_pad_buttons_in(&mc, pads, l), input_map_pad_buttons_in(&mr, pads, l),
             "input_map_pad_buttons_in");
    }
    for (int a = -1; a <= ACTION_COUNT; a++) {
        same(old_input_map_held(keys, a), input_map_held(keys, a), "input_map_held");
        same(old_input_map_held_in(&mc, keys, a), input_map_held_in(&mr, keys, a), "input_map_held_in");
    }
    for (int s = 0; s < 3; s++) {
        old_input_map_stick(keys, s, c), input_map_stick(keys, s, r);
        same(c[0], r[0], "input_map_stick"), same(c[1], r[1], "input_map_stick");
        old_input_map_stick_in(&mc, keys, s, c), input_map_stick_in(&mr, keys, s, r);
        same(c[0], r[0], "input_map_stick_in"), same(c[1], r[1], "input_map_stick_in");
    }
}

// The edits with an id that is none: Rust alone, which must keep the table.
static void edit_with_none(void) {
    static const int none[] = {-1, INT_MIN, INT_MAX, 255, 256, 1000};
    int bad = none[below(6)];
    InputMap before = mr;
    uint8_t list[4], pads[PAD_COUNT] = {0};
    pads[PAD_SOUTH] = 1;
    same(-1, input_map_set_key(&mr, bad, 0, KEY_A), "input_map_set_key with no action");
    same(-1, input_map_set_key(&mr, B_A, 0, bad), "input_map_set_key with no key");
    same(-1, input_map_set_key(&mr, B_A, -1 - (int)below(9), KEY_A), "input_map_set_key with no slot");
    same(-1, input_map_set_key(&mr, B_A, 0, KEY_COUNT), "input_map_set_key with the key after the last");
    same(-1, input_map_set_pad(&mr, bad, 0, PAD_L), "input_map_set_pad with no action");
    same(-1, input_map_set_pad(&mr, B_A, bad, PAD_L), "input_map_set_pad with no layout");
    same(-1, input_map_set_pad(&mr, B_A, 0, bad), "input_map_set_pad with no pad");
    same(0, input_map_pads_of(&mr, B_A, bad, list, 4), "input_map_pads_of with no layout");
    same(0, input_map_pad_buttons_in(&mr, pads, bad), "input_map_pad_buttons_in with no layout");
    same_map(&before, &mr, "an edit with no such id");
    mr.nkeys = bad, mr.npads[0] = bad;   // counts that are none are read as the tables' ends
    input_map_keys_of(&mr, B_A, list, 4), input_map_pads_of(&mr, B_A, 0, list, 4);
    input_map_set_key(&mr, B_A, 0, KEY_A), input_map_set_pad(&mr, B_A, 0, PAD_L);
    if (mr.nkeys < 0 || mr.nkeys > INPUT_BINDING_MAX || mr.npads[0] < 0 || mr.npads[0] > INPUT_PAD_BINDING_MAX)
        fail("the counts of a damaged table");
    mr = before;
}

static void tables(void) {
    old_input_map_reset(), input_map_reset();
    same_map(&old_input_map, &input_map, "input_map_reset");
    // settings from a player's hand
    for (int a = 0; a < ACTION_COUNT; a++) {
        set_there[a] = one_in(3);
        some_line(set_value[a], sizeof set_value[a]);
    }
    if (!one_in(8)) configure();
    for (int i = range(0, 4); i; i--) {
        char button[32], line[700];
        put_case(button, one_in(10) ? "START" : input_action_name(range(0, ACTION_COUNT - 1)));
        some_line(line, sizeof line);
        int c = 0, r = 0;
        BOTH(c = old_input_map_bind(button, line), r = input_map_bind(button, line));
        same(c, r, "input_map_bind");
        same_map(&old_input_map, &input_map, "input_map_bind's table");
        c ? lines_applied++ : lines_refused++;
    }
    mc = old_input_map, mr = input_map;
    same_lists("a table's lists");
    lookups();
    // edits, then the lines they make, read back
    for (int i = range(0, 12); i; i--) {
        int action = range(0, ACTION_COUNT - 1), c, r;
        if (one_in(2)) {
            int slot = one_in(8) ? range(2, 40) : range(0, 1), key = one_in(5) ? KEY_NONE : range(1, KEY_COUNT - 1);
            c = old_input_map_set_key(&mc, action, slot, key), r = input_map_set_key(&mr, action, slot, key);
            same(c, r, "input_map_set_key");
        } else {
            int layout = range(0, 1), pad = one_in(5) ? PAD_NONE : range(1, PAD_COUNT - 1);
            if (one_in(3)) action = range(0, 3), pad = range(1, 4);   // the face buttons, also back to their defaults
            if (!one_in(12) && action >= B_SL_LEFT) action -= B_SL_LEFT;   // the sticks' actions take none in the menu
            c = old_input_map_set_pad(&mc, action, layout, pad), r = input_map_set_pad(&mr, action, layout, pad);
            same(c, r, "input_map_set_pad");
        }
        same_map(&mc, &mr, "an edited table");
        edits++, moved += c >= 0;
    }
    same_lists("an edited table's lists");
    lines_to_settings();
    lookups();
    edit_with_none();
    configure();
    mc = old_input_map, mr = input_map;
    lookups();
}

// ---- settings that name things

static const char *some_setting(void) {
    static const char *const s[] = {NULL, "", "nintendo", "Nintendo", "xbox", "XBOX", "xbox_prompts", "Xbox_Prompts",
                                    "auto", "pc", "PC", "ps", "Ps", "AUTO", "xbox ", "x", "\xd0\xbf", "none"};
    return s[below(sizeof s / sizeof *s)];
}

static void settings(void) {
    for (int i = 0; i < 6; i++) {
        const char *a = some_setting(), *b = some_setting();
        int p = range(-2, 7), l = range(-1, 3), f = range(-1, 7), n = range(0, 2);
        same(old_input_pad_layout_pick(a, n), input_pad_layout_pick(a, n), "input_pad_layout_pick");
        same(old_input_places_wanted(a, p), input_places_wanted(a, p), "input_places_wanted");
        same(old_input_prompts_pick(a, b), input_prompts_pick(a, b), "input_prompts_pick");
        same_text(old_input_prompts_folder(p, a), input_prompts_folder(p, a), "input_prompts_folder");
        same_text(old_input_prompts_style(p, l, f, n), input_prompts_style(p, l, f, n), "input_prompts_style");
    }
    static const double percent[] = {-1, 0, 8, 50, 50.0001, 100, 33.3, NAN, INFINITY, -INFINITY, 1e-300};
    for (int i = 0; i < 3; i++) {
        dead_value[i] = one_in(3) ? NULL : one_in(3) ? "" : "x";
        dead_number[i] = one_in(3) ? percent[below(11)] : rnd() * 0x1p-32 * 60;
    }
    for (int stick = 0; stick < 3; stick++) {
        float c = 0, r = 0;
        BOTH(c = old_input_pad_deadzone(stick), r = input_pad_deadzone(stick));
        if (c != r && !(isnan(c) && isnan(r))) fail("input_pad_deadzone");
    }
}

// ---- sticks

static int32_t some_axis(void) {
    static const int32_t edge[] = {0,     1,     -1,    32767, -32767,  -32768, 32768,
                                   26213, 26214, 30145, 30146, INT_MAX, INT_MIN};
    return one_in(5) ? edge[below(13)] : one_in(20) ? (int32_t)rnd() : range(-32768, 32767);
}

static void same_stick(const int32_t c[2], const int32_t r[2], const char *what) {
    if (c[0] == r[0] && c[1] == r[1]) return;
    printf("C %d %d, Rust %d %d\n", (int)c[0], (int)c[1], (int)r[0], (int)r[1]);
    fail(what);
}

static void sticks(void) {
    static const float odd[] = {0, .5f, 1, 1.2f, -1, 1e-30f, NAN, INFINITY, -INFINITY, 3e38f};
    for (int i = 0; i < 12; i++) {
        int32_t x = some_axis(), y = some_axis(), c[2] = {7, 7}, r[2] = {7, 7};
        float dead = one_in(6) ? odd[below(10)] : (float)below(1 << 20) * 0x1p-21f;
        input_pad_stick(x, y, dead, r);
        if (!(dead >= 0) || dead == 1) {
            if (abs(r[0]) > 32767 || abs(r[1]) > 32767) fail("input_pad_stick's range");
            c[0] = r[0], c[1] = r[1];
        } else {
            old_input_pad_stick(x, y, dead, c);
            same_stick(c, r, "input_pad_stick");
        }
        if (one_in(3)) c[0] = r[0] = x, c[1] = r[1] = y;
        old_input_pad_stick_end(c), input_pad_stick_end(r);
        same_stick(c, r, "input_pad_stick_end");
        double cp = old_input_stick_percent(x, y), rp = input_stick_percent(x, y);
        if (cp != rp) fail("input_stick_percent");

        int32_t dx = one_in(6) ? some_axis() : range(-300, 300), dy = one_in(6) ? some_axis() : range(-300, 300);
        double dt = one_in(8) ? (double)odd[below(10)] * (one_in(2) ? 1e-300 : 1) : (1 + below(50000)) * 1e-6;
        float sens = one_in(8) ? odd[below(10)] : (float)below(1 << 16) * 0x1p-13f;
        if (one_in(10)) dt = 32767 / 1024., sens = 1500 / 1024.f;   // half a step a count: ties
        double k = 32767 * (double)sens / (3000 * dt);
        input_mouse_stick(dx, dy, dt, sens, r);
        if (dt > 0 && sens > 0 && (dy == INT_MIN || !isfinite(dx * k) || !isfinite(dy * k))) {
            fits--;
            if (abs(r[0]) > 32767 || abs(r[1]) > 32767) fail("input_mouse_stick's range");
        } else {
            old_input_mouse_stick(dx, dy, dt, sens, c);
            same_stick(c, r, "input_mouse_stick");
        }
        fits++;
    }
}

// A mouse that rests, starts, moves and stops, read by a poll that is mostly regular.
static void flick(void) {
    InputMouseFlick c, r;
    memset(&c, 0, sizeof c), memset(&r, 0, sizeof r);
    uint64_t now = one_in(8) ? 0 : one_in(8) ? ~0ull - below(1000000000) : (uint64_t)rnd() << 8;
    int threshold = one_in(8) ? range(-3, 3) : range(4, 600), speed = 0, dirx = 0, diry = 0;
    for (int i = 0; i < 160; i++) {
        now += one_in(30) ? below(400000000) : one_in(100) ? -(uint64_t)below(200000000) : 1000000 + below(12000000);
        if (one_in(12)) {
            speed = one_in(2) ? 0 : range(1, one_in(3) ? 400 : 60);
            dirx = range(-100, 100), diry = range(-100, 100);
        }
        int32_t dx = speed * dirx / 100, dy = speed * diry / 100, co[2] = {7, 7}, ro[2] = {7, 7};
        if (one_in(300)) dx = some_axis(), dy = some_axis();
        int on = !one_in(20);
        uint64_t fired = c.fired_ns;
        old_input_mouse_flick_feed(&c, dx, dy, now, threshold, on);
        input_mouse_flick_feed(&r, dx, dy, now, threshold, on);
        if (memcmp(&c, &r, offsetof(InputMouseFlick, out)) || memcmp(c.out, r.out, sizeof c.out)) {
            printf("feed %d: %d %d at %llu, threshold %d, on %d\n", i, (int)dx, (int)dy, (unsigned long long)now,
                   threshold, on);
            fail("input_mouse_flick_feed");
        }
        uint64_t at = now + (one_in(3) ? below(200000000) : 0);
        same(old_input_mouse_flick_stick(&c, at, co), input_mouse_flick_stick(&r, at, ro), "input_mouse_flick_stick");
        same_stick(co, ro, "input_mouse_flick_stick's stick");
        feeds++, flicks += c.fired_ns && c.fired_ns != fired;
    }
}

// ---- gates and one poll

static void gates(void) {
    uint8_t dc[24], dr[24], hc[24] = {0}, hr[24] = {0};
    int mhc = 0, mhr = 0, ohc = 0, ohr = 0;
    for (int i = 0; i < 12; i++) {
        some_down(dc, 24), memcpy(dr, dc, 24);
        int n = one_in(5) ? range(-1, 24) : 24, paused = one_in(3) ? range(1, 2) : 0;
        old_input_pad_pause_gate(paused, dc, hc, n), input_pad_pause_gate(paused, dr, hr, n);
        if (memcmp(dc, dr, 24) || memcmp(hc, hr, 24)) fail("input_pad_pause_gate");
        uint64_t bc = rnd() & 0xffff, br;
        if (one_in(2)) bc |= 1u << B_MINUS | 1u << B_PLUS;
        if (one_in(2)) bc |= 1u << B_STICK_L | 1u << B_STICK_R;
        if (one_in(3)) bc &= ~(uint64_t)(1u << B_MINUS | 1u << B_PLUS | 1u << B_STICK_L | 1u << B_STICK_R);
        br = bc;
        int32_t sc[4] = {some_axis(), 1, 2, 3}, sr[4];
        memcpy(sr, sc, sizeof sr);
        if (one_in(20)) mhc = mhr = 5;
        int open = one_in(4);
        same(old_input_overlay_gate(&ohc, &bc), input_overlay_gate(&ohr, &br), "input_overlay_gate");
        same(old_input_menu_gate(&mhc, open, &bc, sc), input_menu_gate(&mhr, open, &br, sr), "input_menu_gate");
        same(bc, br, "the gates' buttons"), same(ohc, ohr, "input_overlay_gate's latch");
        same(mhc, mhr, "input_menu_gate's latch");
        if (memcmp(sc, sr, sizeof sc)) fail("input_menu_gate's sticks");
    }
}

static void poll(void) {
    static const float odd[] = {0, 1, -1, NAN, INFINITY, 65536, 1e-30f, -65535};
    InputPhysicalState s;
    memset(&s, 0, sizeof s);
    s.keys_on = (uint8_t)(one_in(5) ? 0 : 1 + below(255)), s.pad_connected = (uint8_t)(one_in(3) ? 0 : 1 + below(255));
    some_down(s.keys, KEY_COUNT), some_down(s.pad, PAD_COUNT);
    if (!one_in(3)) s.mouse_stick[0] = some_axis(), s.mouse_stick[1] = some_axis();
    s.walk_key = one_in(10) ? (int)rnd() : range(-1, KEY_COUNT);
    s.walk_scale = one_in(10) ? odd[below(8)] : .2f + (float)below(1000) * .0007f;
    for (int i = 0; i < 4; i++) s.pad_axes[i] = (int16_t)(one_in(4) ? range(-2000, 2000) : some_axis());
    for (int i = 0; i < 2; i++) s.pad_dead[i] = one_in(12) ? one_in(2) ? 1.5f : 65536 : (float)below(51) / 100;
    if (!(fabsf(s.walk_scale) < 65535)) s.walk_scale = .51f, fits--;
    if (s.mouse_stick[0] == INT_MIN && s.mouse_stick[1] == INT_MIN) s.mouse_stick[1] = 0, fits--;
    InputActionState c, r;
    memset(&c, 0x55, sizeof c), memset(&r, 0x55, sizeof r);
    int layout = one_in(4) ? range(-3, 5) : range(0, 1);
    old_input_actions_resolve(&mc, &s, layout, &c), input_actions_resolve(&mr, &s, layout, &r);
    if (c.buttons != r.buttons || c.shake_held != r.shake_held) fail("input_actions_resolve");
    same_stick(c.sl, r.sl, "input_actions_resolve's left stick");
    same_stick(c.sr, r.sr, "input_actions_resolve's right stick");
    fits++, polls++;
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 40000;
    seed = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
    same_map(&old_input_map, &input_map, "the variable input_map at start");
    for (int i = -3; i < 300; i++) {
        same_text(old_input_action_name(i), input_action_name(i), "input_action_name");
        same_text(old_input_key_name(i), input_key_name(i), "input_key_name");
        same_text(old_input_pad_name(i), input_pad_name(i), "input_pad_name");
    }
    for (round_no = 0; round_no < rounds; round_no++) {
        rs = seed * 0x100000001B3ull + (uint64_t)round_no * 0x2545F4914F6CDD1Dull;   // a round repeats by itself
        tables(), settings(), sticks(), gates();
        for (int i = 0; i < 8; i++) poll();
        if (one_in(4)) flick();
    }
    printf("input_parity: same: %ld rounds, seed %llu; lines %ld applied, %ld refused; %ld edits (%ld took a binding "
           "from another action), %ld lines cut to their room; %ld polls; %ld mouse samples (%ld flicks); %ld inputs "
           "left out\n", rounds, (unsigned long long)seed, lines_applied, lines_refused, edits, moved, cut_lines, polls,
           feeds, flicks, rounds * 20 - fits);
    return 0;
}
