// Checks the input core without a device or game data: runtime/input_actions.c (physical inputs to Switch actions)
// and runtime/input_map.c (default tables, bind_ lines, the remapping edits, layout and prompt picks).
//   cc -O2 -Wall -I runtime tests/input_actions_check.c runtime/input_actions.c runtime/input_map.c -lm -o check && ./check
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input_actions.h"
#include "input_gamepad_sdl.h"
#include "input_map.h"

// ---- stubs of what input_map.c takes from the runtime: settings come from a small table the test fills
static const char *cfg_names[8], *cfg_values[8];
static int cfg_n;
const char *cfg_get(const char *name) {
    for (int i = 0; i < cfg_n; i++)
        if (!strcmp(cfg_names[i], name)) return cfg_values[i];
    return NULL;
}
double cfg_double(const char *name) {
    const char *v = cfg_get(name);
    return v ? atof(v) : 0;
}
void rt_log(const char *fmt, ...) { (void)fmt; }
static void cfg_set_test(const char *name, const char *value) {
    cfg_names[cfg_n] = name, cfg_values[cfg_n] = value, cfg_n++;
}
static void cfg_clear(void) { cfg_n = 0; }

static int fails, checks;
#define CHECK(c)                                                                \
    do {                                                                        \
        checks++;                                                               \
        if (!(c)) fails++, fprintf(stderr, "%s:%d: FAILED %s\n", __FILE__, __LINE__, #c); \
    } while (0)
#define BIT(a) (1ull << (a))

static InputPhysicalState fresh(void) {
    InputPhysicalState s;
    memset(&s, 0, sizeof s);
    s.walk_scale = 0.51f;
    s.pad_dead[0] = s.pad_dead[1] = 0.1f;
    return s;
}
static InputActionState run(const InputPhysicalState *s, int layout) {
    InputActionState a;
    input_actions_resolve(&input_map, s, layout, &a);
    return a;
}

static void defaults_and_layouts(void) {
    input_map_reset();
    InputPhysicalState s = fresh();
    s.keys_on = 1;
    s.keys[KEY_E] = s.keys[KEY_LSHIFT] = s.keys[KEY_MOUSE_L] = 1;
    InputActionState a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.buttons == (BIT(B_A) | BIT(B_B) | BIT(B_Y)));

    s = fresh();
    s.pad_connected = 1;
    s.pad[PAD_EAST] = 1;
    CHECK(run(&s, PAD_LAYOUT_NINTENDO).buttons == BIT(B_A));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_B));
    s.pad[PAD_EAST] = 0, s.pad[PAD_SOUTH] = 1;
    CHECK(run(&s, PAD_LAYOUT_NINTENDO).buttons == BIT(B_B));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_A));
    s.pad[PAD_SOUTH] = 0, s.pad[PAD_WEST] = 1;
    CHECK(run(&s, PAD_LAYOUT_NINTENDO).buttons == BIT(B_Y));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_X));
    s.pad[PAD_WEST] = 0, s.pad[PAD_NORTH] = 1;
    CHECK(run(&s, PAD_LAYOUT_NINTENDO).buttons == BIT(B_X));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_Y));
    s.pad[PAD_NORTH] = 0;
    // the triggers, shoulders, d-pad, stick clicks, start and back are the same in both layouts
    const int same[][2] = {{PAD_ZL, B_ZL}, {PAD_ZR, B_ZR}, {PAD_L, B_L}, {PAD_R, B_R}, {PAD_START, B_PLUS},
                           {PAD_BACK, B_MINUS}, {PAD_LSTICK, B_STICK_L}, {PAD_RSTICK, B_STICK_R},
                           {PAD_DPAD_LEFT, B_LEFT}, {PAD_DPAD_UP, B_UP}, {PAD_DPAD_RIGHT, B_RIGHT},
                           {PAD_DPAD_DOWN, B_DOWN}};
    for (size_t i = 0; i < sizeof same / sizeof *same; i++) {
        s.pad[same[i][0]] = 1;
        CHECK(run(&s, PAD_LAYOUT_NINTENDO).buttons == BIT(same[i][1]));
        CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(same[i][1]));
        s.pad[same[i][0]] = 0;
    }
    // paddles press nothing by default
    s.pad[PAD_LPADDLE1] = s.pad[PAD_RPADDLE2] = 1;
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == 0);
    // a layout out of range falls back to Xbox instead of reading past the table
    s = fresh();
    s.pad_connected = 1, s.pad[PAD_SOUTH] = 1;
    CHECK(run(&s, 7).buttons == BIT(B_A));
    CHECK(run(&s, -1).buttons == BIT(B_A));

    // auto picks Nintendo only for a pad whose east button is labelled A; legacy xbox_prompts is the Nintendo layout
    CHECK(input_pad_layout_pick("auto", 1) == PAD_LAYOUT_NINTENDO);
    CHECK(input_pad_layout_pick("auto", 0) == PAD_LAYOUT_XBOX);
    CHECK(input_pad_layout_pick(NULL, 0) == PAD_LAYOUT_XBOX);
    CHECK(input_pad_layout_pick("XBOX", 1) == PAD_LAYOUT_XBOX);
    CHECK(input_places_wanted("xbox", PROMPTS_NINTENDO));
    CHECK(!input_places_wanted("nintendo", PROMPTS_PS));
    CHECK(!input_places_wanted("xbox_prompts", PROMPTS_PC));
    CHECK(!input_places_wanted("auto", PROMPTS_NINTENDO));
    CHECK(input_places_wanted("auto", PROMPTS_PS));
    CHECK(input_places_wanted(NULL, PROMPTS_PC));
    CHECK(input_pad_layout_pick("nintendo", 0) == PAD_LAYOUT_NINTENDO);
    CHECK(input_pad_layout_pick("xbox_prompts", 0) == PAD_LAYOUT_NINTENDO);
    CHECK(input_prompts_pick(NULL, "xbox_prompts") == PROMPTS_XBOX);
    CHECK(input_prompts_pick("", "auto") == PROMPTS_NINTENDO);
    CHECK(input_prompts_pick("PS", "auto") == PROMPTS_PS);
    CHECK(input_prompts_pick("pc", NULL) == PROMPTS_PC);
    CHECK(input_prompts_pick("Auto", "nintendo") == PROMPTS_AUTO);
    CHECK(input_prompts_pick("auto", "xbox_prompts") == PROMPTS_AUTO);
    CHECK(!input_prompts_folder(PROMPTS_AUTO, "xbox"));   // resolved first (input_prompts_resolve), never a folder
}

static void sources(void) {
    input_map_reset();
    // buttons of the keyboard and the pad are ORed
    InputPhysicalState s = fresh();
    s.keys_on = 1, s.keys[KEY_E] = 1;
    s.pad_connected = 1, s.pad[PAD_SOUTH] = 1;
    CHECK(run(&s, PAD_LAYOUT_NINTENDO).buttons == (BIT(B_A) | BIT(B_B)));

    // without the window in front the keys and the mouse do nothing; a disconnected pad's leftovers do nothing
    s = fresh();
    s.keys[KEY_E] = 1, s.keys[KEY_W] = 1, s.mouse_stick[0] = 30000;
    s.pad[PAD_SOUTH] = 1, s.pad_axes[0] = 32767;
    InputActionState a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.buttons == 0 && !a.sl[0] && !a.sl[1] && !a.sr[0] && !a.sr[1] && !a.shake_held);

    // pad stick: SDL's y grows downwards, the Switch's upwards; full deflection reaches full
    s = fresh();
    s.pad_connected = 1, s.pad_axes[1] = -32768, s.pad_axes[2] = 32767;
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sl[0] == 0 && a.sl[1] == 32767);
    CHECK(a.sr[0] == 32767 && a.sr[1] == 0);
    s.pad_axes[1] = 32767;
    CHECK(run(&s, PAD_LAYOUT_XBOX).sl[1] == -32767);
    // the dead zone: a drifting stick rests at 0, each stick has its own
    s = fresh();
    s.pad_connected = 1, s.pad_axes[0] = 3000, s.pad_axes[2] = 3000;   // ~9 %
    s.pad_dead[0] = 0.10f, s.pad_dead[1] = 0.05f;
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sl[0] == 0 && a.sl[1] == 0);
    CHECK(a.sr[0] > 0 && a.sr[0] < 3000);

    // the right stick's far end: full from 92 % out, so a flick that stops short still passes Z-A's 99 % (ZL target
    // switch); no step on the way, nothing changes below 80 %, and the left stick is left alone
    s = fresh();
    s.pad_connected = 1;
    s.pad_axes[0] = s.pad_axes[2] = 30800;   // 94 %, about 93.5 % after a 0.08 dead zone
    s.pad_dead[0] = s.pad_dead[1] = 0.08f;
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sr[0] == 32767 && a.sr[1] == 0);
    CHECK(a.sl[0] > 0 && a.sl[0] < 30800);
    s.pad_dead[1] = 0;
    s.pad_axes[2] = -21800, s.pad_axes[3] = 21800;   // a diagonal at 94 %: same direction, full length
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sr[0] == -23170 && a.sr[1] == -23170);
    s.pad_axes[3] = 0;
    s.pad_axes[2] = 26000;   // 79 %
    CHECK(run(&s, PAD_LAYOUT_XBOX).sr[0] == 26000);
    for (int v = 0, was = 0; v <= 32767; v += 50) {
        s.pad_axes[2] = (int16_t)v;
        int now = run(&s, PAD_LAYOUT_XBOX).sr[0];
        CHECK(now >= was && now >= v && now - was <= 100);
        was = now;
    }

    // keyboard sticks: a diagonal is on the unit circle; up is +y
    s = fresh();
    s.keys_on = 1, s.keys[KEY_W] = 1, s.keys[KEY_D] = 1;
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sl[0] == 23170 && a.sl[1] == 23170);
    s.keys[KEY_D] = 0;
    CHECK(run(&s, PAD_LAYOUT_XBOX).sl[1] == 32767);
    s.keys[KEY_W] = 0, s.keys[KEY_UP] = 1;   // the arrow keys are the right stick
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sr[1] == 32767 && a.sl[1] == 0);

    // the walk key scales the keyboard's sticks only
    s = fresh();
    s.keys_on = 1, s.walk_key = KEY_LALT, s.walk_scale = 0.51f;
    s.keys[KEY_W] = 1, s.keys[KEY_LALT] = 1;
    CHECK(run(&s, PAD_LAYOUT_XBOX).sl[1] == (int32_t)(32767 * 0.51f));
    s.pad_connected = 1, s.pad_axes[1] = -32768;   // a pad at full tilt keeps its full value
    CHECK(run(&s, PAD_LAYOUT_XBOX).sl[1] == 32767);
    s.keys[KEY_LALT] = 0, s.pad_connected = 0;
    CHECK(run(&s, PAD_LAYOUT_XBOX).sl[1] == 32767);

    // each stick takes the source with the longer deflection, whole: no axis of one source with one of another
    s = fresh();
    s.keys_on = 1, s.keys[KEY_D] = 1;                  // keyboard left stick: x full
    s.pad_connected = 1, s.pad_axes[1] = -16000;       // pad left stick: half up
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sl[0] == 32767 && a.sl[1] == 0);
    s.keys[KEY_LALT] = 1, s.walk_key = KEY_LALT;       // keyboard walking (51 %): the half-tilted pad is longer
    s.pad_axes[1] = -20000;
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sl[0] == 0 && a.sl[1] > 16711);
    // a tie keeps the earlier source (the pad)
    s = fresh();
    s.keys_on = 1, s.keys[KEY_A] = 1;                  // keyboard: full left
    s.pad_connected = 1, s.pad_axes[0] = 32767;        // pad: full right
    s.pad_dead[0] = 0;
    CHECK(run(&s, PAD_LAYOUT_XBOX).sl[0] == 32767);

    // the mouse drives the right stick when it moves more than the others
    s = fresh();
    s.keys_on = 1, s.mouse_stick[0] = -20000, s.mouse_stick[1] = 1000;
    s.pad_connected = 1, s.pad_axes[2] = 10000;
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sr[0] == -20000 && a.sr[1] == 1000);
    s.mouse_stick[0] = 100, s.mouse_stick[1] = 0;
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sr[0] > 0 && a.sr[0] != 100);

    // the shake key is reported, never a button bit
    s = fresh();
    s.keys_on = 1, s.keys[KEY_G] = 1;
    a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.shake_held == 1 && a.buttons == 0);

    // mouse buttons arrive as KEY_MOUSE_*: the defaults press Y and ZL
    s = fresh();
    s.keys_on = 1, s.keys[KEY_MOUSE_R] = 1;
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_ZL));
}

static void copies_and_edits(void) {
    input_map_reset();
    // the resolver reads the table it is given, not the global one
    InputMap m = input_map;
    int lost = input_map_set_pad(&m, B_A, PAD_LAYOUT_XBOX, PAD_RPADDLE1);
    CHECK(lost == -1);
    InputPhysicalState s = fresh();
    s.pad_connected = 1, s.pad[PAD_RPADDLE1] = 1;
    InputActionState a;
    input_actions_resolve(&m, &s, PAD_LAYOUT_XBOX, &a);
    CHECK(a.buttons == BIT(B_A));
    input_actions_resolve(&m, &s, PAD_LAYOUT_NINTENDO, &a);   // a remapped face button is physical in every layout
    CHECK(a.buttons == BIT(B_A));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == 0);

    // a swap: A onto the east button gives B the south one
    m = input_map;
    lost = input_map_set_pad(&m, B_A, PAD_LAYOUT_XBOX, PAD_EAST);
    CHECK(lost == B_B);
    s = fresh();
    s.pad_connected = 1, s.pad[PAD_SOUTH] = 1;
    input_actions_resolve(&m, &s, PAD_LAYOUT_XBOX, &a);
    CHECK(a.buttons == BIT(B_B));

    // a key moves from the action that had it
    m = input_map;
    lost = input_map_set_key(&m, B_X, 0, KEY_E);
    CHECK(lost == B_A);
    s = fresh();
    s.keys_on = 1, s.keys[KEY_E] = 1;
    input_actions_resolve(&m, &s, PAD_LAYOUT_XBOX, &a);
    CHECK(a.buttons == BIT(B_X));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_A));

    // input_map_line of an edited table, read back through bind_ lines, gives the same table
    char line[256];
    input_map_line(&m, B_A, line, sizeof line);
    CHECK(line[0] != 0);
    char xline[256];
    input_map_line(&m, B_X, xline, sizeof xline);
    input_map_line(&m, B_B, line, sizeof line);
    CHECK(line[0] == 0);   // untouched: no line needed
    char aline[256];
    input_map_line(&m, B_A, aline, sizeof aline);
    cfg_clear();
    cfg_set_test("TOTK_BIND_A", aline);
    cfg_set_test("TOTK_BIND_X", xline);
    input_map_configure();
    for (int act = 0; act < ACTION_COUNT; act++) {
        uint8_t k1[INPUT_BINDING_MAX], k2[INPUT_BINDING_MAX];
        int n1 = input_map_keys_of(&m, act, k1, INPUT_BINDING_MAX), n2 = input_map_keys_of(&input_map, act, k2, INPUT_BINDING_MAX);
        CHECK(n1 == n2 && !memcmp(k1, k2, (size_t)n1));
        for (int l = 0; l < PAD_LAYOUT_COUNT; l++) {
            uint8_t p1[INPUT_PAD_BINDING_MAX], p2[INPUT_PAD_BINDING_MAX];
            int c1 = input_map_pads_of(&m, act, l, p1, INPUT_PAD_BINDING_MAX),
                c2 = input_map_pads_of(&input_map, act, l, p2, INPUT_PAD_BINDING_MAX);
            CHECK(c1 == c2 && !memcmp(p1, p2, (size_t)c1));
        }
    }
    cfg_clear();
    input_map_reset();
}

static void bind_lines(void) {
    input_map_reset();
    InputPhysicalState s = fresh();
    s.keys_on = 1, s.pad_connected = 1;
    // none: the action has no input at all
    CHECK(input_map_bind("A", "none"));
    s.keys[KEY_E] = 1, s.pad[PAD_SOUTH] = 1;
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == 0);
    // key:default keeps the keys, a pad part not named is left unbound
    input_map_reset();
    CHECK(input_map_bind("a", "key:default"));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_A));
    s.keys[KEY_E] = 0;
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == 0);
    // pad:default keeps each layout's own button; several entries and a paddle
    input_map_reset();
    CHECK(input_map_bind("A", " pad:default , pad:lpaddle1, key:J "));
    s = fresh();
    s.keys_on = 1, s.pad_connected = 1, s.pad[PAD_EAST] = 1;
    CHECK(run(&s, PAD_LAYOUT_NINTENDO).buttons == BIT(B_A));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_B));
    s.pad[PAD_EAST] = 0, s.pad[PAD_LPADDLE1] = 1;
    CHECK(run(&s, PAD_LAYOUT_NINTENDO).buttons == BIT(B_A));
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_A));
    s.pad[PAD_LPADDLE1] = 0, s.keys[KEY_J] = 1;
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_A));
    // stick directions and SHAKE take keys only; a line of only invalid entries keeps the bindings
    input_map_reset();
    CHECK(!input_map_bind("LSTICK_UP", "pad:south"));
    CHECK(!input_map_bind("A", "pad:nosuch, key:nosuch"));
    CHECK(!input_map_bind("NOSUCH", "key:e"));
    s = fresh();
    s.keys_on = 1, s.keys[KEY_W] = 1, s.keys[KEY_E] = 1;
    InputActionState a = run(&s, PAD_LAYOUT_XBOX);
    CHECK(a.sl[1] == 32767 && a.buttons == BIT(B_A));
    // an unknown entry beside a valid one is skipped, the valid one applies
    CHECK(input_map_bind("A", "key:k, bogus"));
    s.keys[KEY_E] = 0, s.keys[KEY_K] = 1;
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_A));
    // a key a bind line takes leaves the defaults of the actions without a line
    cfg_clear();
    cfg_set_test("TOTK_BIND_X", "key:t, pad:default");
    input_map_configure();
    s = fresh();
    s.keys_on = 1, s.keys[KEY_T] = 1;
    CHECK(run(&s, PAD_LAYOUT_XBOX).buttons == BIT(B_X));
    cfg_clear();
    input_map_reset();
}

// The prompt image table for the settings and the pad (input_prompts_style), auto following the pad's family.
static int same(const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); }
static void prompt_styles(void) {
    CHECK(input_prompts_pick("auto", NULL) == PROMPTS_AUTO);
    CHECK(input_prompts_pick("AUTO", "xbox") == PROMPTS_AUTO);
    CHECK(input_prompts_pick("bogus", NULL) == PROMPTS_NINTENDO);
    CHECK(input_prompts_folder(PROMPTS_AUTO, "xbox") == NULL);   // no RomFS folder: images only
    int N = PAD_LAYOUT_NINTENDO, X = PAD_LAYOUT_XBOX;
    CHECK(same(input_prompts_style(PROMPTS_NINTENDO, X, GP_FAMILY_XBOX, 1), NULL));
    CHECK(same(input_prompts_style(PROMPTS_PC, N, GP_FAMILY_PLAYSTATION, 0), "pc"));
    CHECK(same(input_prompts_style(PROMPTS_PS, N, GP_FAMILY_NONE, 0), "ps"));
    CHECK(same(input_prompts_style(PROMPTS_PS, X, GP_FAMILY_NONE, 0), "ps-label"));
    CHECK(same(input_prompts_style(PROMPTS_XBOX, N, GP_FAMILY_NONE, 0), "xbox"));
    CHECK(same(input_prompts_style(PROMPTS_XBOX, X, GP_FAMILY_NONE, 0), "xbox-label"));
    CHECK(same(input_prompts_style(PROMPTS_AUTO, X, GP_FAMILY_XBOX, 1), "xbox-label"));
    CHECK(same(input_prompts_style(PROMPTS_AUTO, N, GP_FAMILY_XBOX, 1), "xbox"));
    CHECK(same(input_prompts_style(PROMPTS_AUTO, X, GP_FAMILY_PLAYSTATION, 0), "ps-label"));
    CHECK(same(input_prompts_style(PROMPTS_AUTO, X, GP_FAMILY_STEAM, 1), "xbox-label"));
    CHECK(same(input_prompts_style(PROMPTS_AUTO, X, GP_FAMILY_STEAM, 0), NULL));
    CHECK(same(input_prompts_style(PROMPTS_AUTO, N, GP_FAMILY_NINTENDO, 0), NULL));
    CHECK(same(input_prompts_style(PROMPTS_AUTO, X, GP_FAMILY_GENERIC, 1), NULL));
    CHECK(same(input_prompts_style(PROMPTS_AUTO, X, GP_FAMILY_NONE, 0), NULL));
}

static void pad_pause(void) {
    uint8_t down[2] = {1, 0}, held[2] = {0};
    input_pad_pause_gate(0, down, held, 2);
    CHECK(down[0]);   // in front: a button counts
    input_pad_pause_gate(1, down, held, 2);
    CHECK(!down[0] && !down[1]);   // behind another program: nothing is pressed
    down[0] = down[1] = 1;
    input_pad_pause_gate(0, down, held, 2);
    CHECK(!down[0] && down[1]);   // held through the pause's end does nothing, a new press counts
    down[0] = 0;
    input_pad_pause_gate(0, down, held, 2);
    down[0] = 1;
    input_pad_pause_gate(0, down, held, 2);
    CHECK(down[0]);   // and counts again after a release
}

// The mouse flick (ZL target switch): samples every 16 ms, like camera updates.
static uint64_t ft;
static int feed(InputMouseFlick *f, int dx, int dy, int on, int32_t out[2]) {
    ft += 16000000ull;
    input_mouse_flick_feed(f, dx, dy, ft, 200, on);
    out[0] = out[1] = 0;
    return input_mouse_flick_stick(f, ft, out);
}
static void idle(InputMouseFlick *f, int n) {
    int32_t s[2];
    while (n--) feed(f, 0, 0, 1, s);
}
static void mouse_flick(void) {
    InputMouseFlick f;
    int32_t s[2];
    memset(&f, 0, sizeof f);
    ft = 1000000000ull;
    CHECK(!feed(&f, 900, 0, 1, s));   // the first sample may be counts piled up: dropped
    idle(&f, 10);
    CHECK(!feed(&f, 90, 0, 1, s));
    CHECK(!feed(&f, 90, 0, 1, s));
    CHECK(feed(&f, 90, 0, 1, s) && s[0] == 32767 && s[1] == 0);   // 270 counts in 48 ms from rest
    int lasted = 1;
    while (feed(&f, 0, 0, 1, s)) lasted++;
    CHECK(lasted * 16 >= 100 && lasted * 16 <= 150);
    idle(&f, 10);
    CHECK(feed(&f, -200, -200, 1, s) && s[0] == -23170 && s[1] == 23170);   // left and up: the stick's up is +y
    idle(&f, 20);
    // small movements and slow or steady panning never flick
    for (int i = 0; i < 200; i++) CHECK(!feed(&f, 12, 0, 1, s));
    for (int i = 0; i < 200; i++) CHECK(!feed(&f, 3, 2, 1, s));
    idle(&f, 10);
    for (int i = 0; i < 4; i++) CHECK(!feed(&f, 45, 0, 1, s));   // 180 counts, under the threshold
    idle(&f, 10);
    // a pan already under way that speeds up is the camera, not a flick
    for (int i = 0; i < 20; i++) feed(&f, 20, 0, 1, s);
    for (int i = 0; i < 6; i++) CHECK(!feed(&f, 150, 0, 1, s));
    idle(&f, 10);
    // off (ZL not held): nothing; releasing ZL drops a running pulse
    CHECK(!feed(&f, 900, 0, 0, s));
    idle(&f, 10);
    CHECK(feed(&f, 900, 0, 1, s));
    CHECK(!feed(&f, 0, 0, 0, s));
    idle(&f, 20);
    // one movement is one flick, and a second one right behind a pulse waits for the stick to rest
    CHECK(feed(&f, 900, 0, 1, s));
    idle(&f, 5);
    CHECK(feed(&f, -900, 0, 1, s) && s[0] == 32767);   // still the first pulse
    idle(&f, 3);
    CHECK(!feed(&f, 0, 0, 1, s));
    idle(&f, 20);
    // after a stall the piled-up counts are not a flick
    ft += 500000000ull;
    CHECK(!feed(&f, 900, 0, 1, s));
    // threshold 0 turns it off
    idle(&f, 10);
    ft += 16000000ull;
    input_mouse_flick_feed(&f, 900, 0, ft, 0, 1);
    CHECK(!input_mouse_flick_stick(&f, ft, s));
}

int main(void) {
    mouse_flick();
    pad_pause();
    defaults_and_layouts();
    sources();
    copies_and_edits();
    bind_lines();
    prompt_styles();
    if (fails) {
        fprintf(stderr, "input actions: %d of %d checks failed\n", fails, checks);
        return 1;
    }
    printf("input actions: %d checks passed\n", checks);
    return 0;
}
