// Host input for nn::hid (runtime/ov_input.c): an SDL3 gamepad (no SDL window needed), the keyboard and the mouse,
// merged into Switch npad button bits and stick axes. Button order follows libnx HidNpadButton (ISC). The key and pad
// bindings are the tables in input_map.c (lumen.ini overrides them). The keyboard and the mouse come from the window
// system's back end (input_wsys.h: input_win.c with Win32, input_sdl.c with SDL), which also owns the cursor capture.
// Keys and their map: docs/controls.md.
// The gamepad also rumbles (input_rumble) and, when it has a gyro and an accelerometer, feeds the six-axis sensor from a
// thread of its own (input_motion_start).
//
// The gamepad itself (opening, hot-plug, reading, rumble, sensors) is input_gamepad_sdl.c; this file owns its threads.
// Every SDL gamepad call outside start() runs on the gamepad thread (pad_main) or the motion thread, under sdl_lock,
// never on a thread of the game: SDL_UpdateGamepads runs SDL's device detection, and a controller that connects, sleeps
// or drops makes it open the device and talk to it (a Switch Pro Controller's handshake, HID enumeration) for hundreds
// of milliseconds under SDL's joystick lock, which every other SDL gamepad call takes too. The game polls nn::hid on
// its own threads every frame, so it reads the state the gamepad thread last published (pad_now, under snap_lock,
// which nothing holds across an SDL call), and rumble writes are handed to the gamepad thread the same way. Ported
// from valentderah/totk-pc-recomp 6e6a3664 (#1768, #740), adapted to this input.c.
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "cfg.h"
#include "host.h"
#include "input.h"
#include "input_actions.h"
#include "input_gamepad_sdl.h"
#include "input_map.h"
#include "input_wsys.h"
#include "nvn_api.h"
#include "ui/menu.h"
#include "vk.h"
#include "platform/platform.h"

enum { STICK_MAX = 32767, STICK_DIR = 16384 };
#define TEST_PAD_NAME "TotK test gamepad"   // TOTK_TEST_PAD

static PlatMutex lock = PLAT_MUTEX_INIT;
static PlatMutex sdl_lock = PLAT_MUTEX_INIT;    // every SDL gamepad call after start(); pad_main holds it through SDL_UpdateGamepads
static PlatMutex snap_lock = PLAT_MUTEX_INIT;   // pad_now and the pending rumble; held for a copy only, never across an SDL call
static int state;                    // 0 not started, 1 running, -1 disabled or SDL failed
static volatile int32_t g_block, g_menu;   // text entry / host menu: 0 off, 1 open, 2 waiting for release
static uint32_t pad_layout_gen;     // the gamepad generation pad_layout was picked for
static int pad_layout = -1;          // PAD_LAYOUT_* in effect for the open gamepad, -1 to pick again; live (cfg_version)
static unsigned pad_layout_seen;
static volatile int32_t pad_layout_shown = -1;   // pad_layout for the menu (any thread), -1 without a gamepad
static int motion_thread;            // 0 not started, 1 running, -1 off (TOTK_MOTION=0, no SDL)
static int pad_thread;               // the gamepad thread: 0 not started, 1 running

// The open gamepad's raw state and profile as the gamepad thread last read them (input_gamepad_sdl.c, under snap_lock):
// one snapshot, so a reader never sees one pad's buttons with another pad's labels.
typedef GpState PadNow;
static PadNow pad_now;
// A rumble the game asked for, for the pad of generation gen: dropped when the pad changed meanwhile. Under snap_lock.
static struct { int pending; uint16_t low, high; uint32_t ms; int triggers; uint32_t gen; } rumble_req;

// TOTK_INPUT_SCRIPT=<file>: lines "<frame> <button> [hold]" or "<frame> LSTICK|RSTICK <x> <y> [hold]", ORed into the real input.
// <frame> and its hold are 60 Hz ticks of game time since the first present (frame_step_ticks: presents at 60 fps), so
// the title menus get the presses at the same game time at any frame limit. A line "@<ms> ..." is timed instead: <ms>
// and its hold are milliseconds of the world clock (frame_step_world_us, game time since the loaded save's first
// frame), so it lands at the same game time at any frame rate and load length. A timed event shorter than a frame is
// applied once. In a script with timed lines (a recording) the untimed ones belong before the world clock: they stop
// when it starts, as the load ends at another tick in each run.
// at, hold: ticks, or microseconds of the world clock when timed.
typedef struct { uint64_t at, hold; int bit, stick, timed; int32_t x, y; int logged; char text[48]; } ScriptEv;
static const struct { const char *name; int bit; } script_buttons[] = {
    {"A", B_A}, {"B", B_B}, {"X", B_X}, {"Y", B_Y}, {"LCLICK", B_STICK_L}, {"RCLICK", B_STICK_R}, {"L", B_L}, {"R", B_R},
    {"ZL", B_ZL}, {"ZR", B_ZR}, {"PLUS", B_PLUS}, {"MINUS", B_MINUS}, {"LEFT", B_LEFT}, {"UP", B_UP}, {"RIGHT", B_RIGHT}, {"DOWN", B_DOWN},
};
static ScriptEv *script_ev;
static int script_n, script_state;   // 0 not loaded, 1 loaded
static int script_mixed;             // the script has timed lines: its untimed ones end where the world clock starts
static int32_t script_mouse[2];      // one-shot raw counts, consumed by the camera hook; under lock

static void script_load(void) {
    script_state = 1;
    const char *path = cfg_get("TOTK_INPUT_SCRIPT");
    if (!path || !*path) return;
    FILE *f = fopen(path, "r");
    if (!f) { rt_log("input: cannot open TOTK_INPUT_SCRIPT %s", path); return; }
    char line[256];
    int cap = 0, ln = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        char *h = strchr(line, '#');
        if (h) *h = 0;
        char name[32];
        double at;
        int off = 0, timed = line[0] == '@';
        if (sscanf(line + timed, "%lf %31s%n", &at, name, &off) < 2 || at < 0) continue;
        off += timed;
        double unit = timed ? 1000.0 : 1.0;   // ms to us, or presents
        ScriptEv e = {.at = (uint64_t)(at * unit + 0.5), .hold = timed ? 66667 : 4, .bit = -1, .timed = timed};
        long a, b;
        double c;
        if (!strcmp(name, "MOUSE") || !strcmp(name, "LSTICK") || !strcmp(name, "RSTICK")) {
            int n = sscanf(line + off, "%ld %ld %lf", &a, &b, &c);
            if (n < 2) { rt_log("input: script line %d: %s needs x y [hold]", ln, name); continue; }
            e.stick = name[0] == 'M' ? 3 : name[0] == 'L' ? 1 : 2; e.x = (int32_t)a; e.y = (int32_t)b;
            if (e.stick == 3) e.hold = 1;   // a displacement, never a held speed
            if (n >= 3 && c > 0) e.hold = (uint64_t)(c * unit + 0.5);
            snprintf(e.text, sizeof e.text, "%s %d %d", name, e.x, e.y);
        } else {
            for (size_t i = 0; i < sizeof script_buttons / sizeof *script_buttons; i++)
                if (!strcmp(name, script_buttons[i].name)) e.bit = script_buttons[i].bit;
            if (e.bit < 0) { rt_log("input: script line %d: unknown button %s", ln, name); continue; }
            if (sscanf(line + off, "%lf", &c) == 1 && c > 0) e.hold = (uint64_t)(c * unit + 0.5);
            snprintf(e.text, sizeof e.text, "%s", name);
        }
        if (script_n == cap) {
            cap = cap ? cap * 2 : 32;
            script_ev = realloc(script_ev, (size_t)cap * sizeof *script_ev);
            if (!script_ev) { script_n = 0; fclose(f); return; }
        }
        script_ev[script_n++] = e;
        script_mixed |= timed;
    }
    fclose(f);
    rt_log("input: script %s, %d events", path, script_n);
}

static void script_apply(uint64_t *b, int32_t sl[2], int32_t sr[2]) {
    if (!script_state) script_load();
    if (!script_n) return;
    uint64_t fr = __atomic_load_n(&gfx_counters.frames, __ATOMIC_RELAXED), tick = frame_step_ticks();
    int64_t w = frame_step_world_us();
    for (int i = 0; i < script_n; i++) {
        ScriptEv *e = &script_ev[i];
        if (e->timed ? w < 0 : script_mixed && w >= 0) continue;
        uint64_t now = e->timed ? (uint64_t)w : tick;
        if (now < e->at || (now >= e->at + e->hold && (e->logged || !e->timed))) continue;
        if (e->stick == 3 && e->logged) continue;
        if (!e->logged) {
            e->logged = 1;
            if (e->timed) rt_log("input: script frame %llu at %.1f ms: %s", (unsigned long long)fr, w / 1000.0, e->text);
            else rt_log("input: script frame %llu tick %llu: %s", (unsigned long long)fr, (unsigned long long)tick, e->text);
        }
        if (e->stick == 3) {
            int64_t x = (int64_t)script_mouse[0] + e->x, y = (int64_t)script_mouse[1] + e->y;
            script_mouse[0] = (int32_t)(x < INT32_MIN ? INT32_MIN : x > INT32_MAX ? INT32_MAX : x);
            script_mouse[1] = (int32_t)(y < INT32_MIN ? INT32_MIN : y > INT32_MAX ? INT32_MAX : y);
        } else if (e->stick) { int32_t *s = e->stick == 1 ? sl : sr; s[0] = e->x; s[1] = e->y; }
        else *b |= 1ull << e->bit;
    }
}

// TOTK_INPUT_RECORD=<file>: writes the merged input as TOTK_INPUT_SCRIPT lines, one per button press and per stick
// segment, so a played session replays as a script. A stick segment ends when an axis moves by more than REC_STICK_STEP.
// An event that begins on the world clock is written timed ("@<ms>", hold in ms), one before it in ticks
// (frame_step_ticks). When the world clock starts, held buttons and sticks are cut there and go on as timed events.
enum { REC_STICK_STEP = 2048 };
static FILE *rec;
static int rec_state;                // 0 not opened, 1 recording, -1 off
static uint64_t rec_down[16];        // tick + 1 at which each button went down, 0 while up
static int64_t rec_down_w[16];       // the world clock then, -1 before it started
static uint64_t rec_stick_from[2];   // tick + 1 at which the current non-zero stick segment began
static int64_t rec_stick_w[2];
static int32_t rec_stick[2][2];
static int64_t rec_last_w = -1;      // the world clock at the previous apply

// "<tick> <what> <hold>" or "@<ms> <what> <hold ms>": from tick from and world clock from_w to now.
static void rec_line(uint64_t from, int64_t from_w, uint64_t fr, int64_t w, const char *what) {
    if (from_w >= 0 && w >= from_w)
        fprintf(rec, "@%.1f %s %.1f\n", from_w / 1000.0, what, (w > from_w ? w - from_w : 1000) / 1000.0);
    else
        fprintf(rec, "%llu %s %llu\n", (unsigned long long)from, what, (unsigned long long)(fr > from ? fr - from : 1));
}

static void rec_close_stick(int s, uint64_t fr, int64_t w) {
    if (!rec_stick_from[s]) return;
    char what[48];
    snprintf(what, sizeof what, "%s %d %d", s ? "RSTICK" : "LSTICK", rec_stick[s][0], rec_stick[s][1]);
    rec_line(rec_stick_from[s] - 1, rec_stick_w[s], fr, w, what);
    rec_stick_from[s] = 0;
}

static void rec_flush_all(void) {
    if (rec_state != 1) return;
    uint64_t fr = frame_step_ticks() + 1;
    int64_t w = frame_step_world_us();
    for (int i = 0; i < 16; i++)
        if (rec_down[i]) { rec_line(rec_down[i] - 1, rec_down_w[i], fr, w, script_buttons[i].name); rec_down[i] = 0; }
    rec_close_stick(0, fr, w);
    rec_close_stick(1, fr, w);
    fflush(rec);
}

static void rec_apply(uint64_t b, const int32_t sl[2], const int32_t sr[2]) {
    if (!rec_state) {
        const char *path = cfg_get("TOTK_INPUT_RECORD");   // no default: not recording when unset
        rec = path && *path ? fopen(path, "w") : NULL;
        rec_state = rec ? 1 : -1;
        if (path && *path && !rec) rt_log("input: cannot open TOTK_INPUT_RECORD %s", path);
        if (rec) { fprintf(rec, "# Recorded input (TOTK_INPUT_RECORD); frame = 60 Hz ticks of game time, @ms = world clock.\n"); atexit(rec_flush_all);
                   rt_log("input: recording to %s", path); }
    }
    if (rec_state != 1) return;
    uint64_t fr = frame_step_ticks();
    int64_t w = frame_step_world_us();
    int wrote = 0;
    if (w >= 0 && rec_last_w < 0) {   // the world clock starts: what is held goes on as timed events from @0
        for (int i = 0; i < 16; i++)
            if (rec_down[i]) {
                rec_line(rec_down[i] - 1, -1, fr, -1, script_buttons[i].name);
                rec_down[i] = fr + 1, rec_down_w[i] = w;
                wrote = 1;
            }
        for (int s = 0; s < 2; s++)
            if (rec_stick_from[s]) {
                rec_close_stick(s, fr, -1);
                rec_stick_from[s] = fr + 1, rec_stick_w[s] = w;
                wrote = 1;
            }
    }
    rec_last_w = w;
    for (int i = 0; i < 16; i++) {
        int bit = script_buttons[i].bit, down = (b >> bit & 1) != 0;
        if (down && !rec_down[i]) rec_down[i] = fr + 1, rec_down_w[i] = w;
        else if (!down && rec_down[i]) {
            rec_line(rec_down[i] - 1, rec_down_w[i], fr, w, script_buttons[i].name);
            rec_down[i] = 0;
            wrote = 1;
        }
    }
    const int32_t *st[2] = {sl, sr};
    for (int s = 0; s < 2; s++) {
        int moved = abs(st[s][0] - rec_stick[s][0]) > REC_STICK_STEP || abs(st[s][1] - rec_stick[s][1]) > REC_STICK_STEP ||
                    ((st[s][0] || st[s][1]) != (rec_stick[s][0] || rec_stick[s][1]));
        if (!moved) continue;
        if (rec_stick_from[s]) { rec_close_stick(s, fr, w); wrote = 1; }
        rec_stick[s][0] = st[s][0]; rec_stick[s][1] = st[s][1];
        if (st[s][0] || st[s][1]) rec_stick_from[s] = fr + 1, rec_stick_w[s] = w;
    }
    if (wrote) fflush(rec);
}

// Mouse flick (input_map.h): with ZL held, a quick mouse movement also flicks the right stick, which is how Z-A takes
// the next target; the mouse look keeps the mouse off the stick, so without this only a gamepad or the arrow keys can.
// TOTK_MOUSE_FLICK is the travel in mouse counts, 0 = off. Under `lock`.
static InputMouseFlick flick;
static int flick_zl;   // ZL held and ZR not, as of the last poll (ZL+ZR aims a throw: the mouse only aims then)
static unsigned flick_seen;
static int flick_counts;
static void flick_feed(int32_t dx, int32_t dy, uint64_t now) {
    unsigned ver = cfg_version();
    if (flick_seen != ver + 1) {
        flick_seen = ver + 1;
        double v = cfg_double("TOTK_MOUSE_FLICK");
        flick_counts = v < 1 ? 0 : v > 2000 ? 2000 : (int)v;
    }
    input_mouse_flick_feed(&flick, dx, dy, now, flick_counts, flick_zl);
}

void input_direct_mouse_sample(int enabled, int32_t *dx, int32_t *dy) {
    plat_mutex_lock(&lock);
    enabled = enabled && !g_block && !g_menu;
    if (g_block || g_menu) {   // motion made over a menu must not turn the camera afterwards
        int32_t x, y;
        ikb_mouse_take(&x, &y);
    }
    *dx = script_mouse[0]; *dy = script_mouse[1];
    script_mouse[0] = script_mouse[1] = 0;
    if (!enabled) { *dx = *dy = 0; }
    else if (ikb_captured() && ikb_foreground() && input_cursor_allowed()) {
        int32_t x, y;
        ikb_mouse_take(&x, &y);
        int64_t sx = (int64_t)*dx + x, sy = (int64_t)*dy + y;
        *dx = (int32_t)(sx < INT32_MIN ? INT32_MIN : sx > INT32_MAX ? INT32_MAX : sx);
        *dy = (int32_t)(sy < INT32_MIN ? INT32_MIN : sy > INT32_MAX ? INT32_MAX : sy);
    }
    if (enabled && (*dx || *dy) && rec_state == 1) {
        char what[80];
        snprintf(what, sizeof what, "MOUSE %d %d", *dx, *dy);
        int64_t w = frame_step_world_us();
        uint64_t tick = frame_step_ticks();
        rec_line(tick, w, tick + 1, w, what);
        fflush(rec);
    }
    if (enabled) flick_feed(*dx, *dy, plat_now_ns());
    plat_mutex_unlock(&lock);
}

static float mouse_sens = -1;              // TOTK_MOUSE_SENS, 0 = mouse camera off; live (cfg_version)
static unsigned mouse_sens_seen;

static float mouse_sens_get(void) {
    unsigned ver = cfg_version();
    if (mouse_sens >= 0 && ver == mouse_sens_seen) return mouse_sens;
    mouse_sens_seen = ver;
    double v = cfg_double("TOTK_MOUSE_SENS");
    mouse_sens = (float)(v < 0 ? 0 : v > 10 ? 10 : v);
    return mouse_sens;
}

// Mouse look (Z-A gameplay camera): rt_za_mouse_look adds the mouse's turn to the camera's own angle deltas once per
// camera update, so the mouse is not limited by the stick's full deflection. While camera updates keep coming (every
// 150 ms), the mouse does not also drive the virtual right stick. TOTK_MOUSE_LOOK=0 turns it off.
static uint64_t ml_seen_ns;   // plat_now_ns of the last camera update that used the mouse look
static int ml_state;          // 0 not read yet, 1 on, -1 off
static int ml_on(void) {
    if (!ml_state) {
        const char *e = getenv("TOTK_MOUSE_LOOK");
        ml_state = e && !strcmp(e, "0") ? -1 : 1;
    }
    return ml_state > 0;
}
static int ml_active(uint64_t now) {
    return ml_on() && ml_seen_ns && now - ml_seen_ns < 150000000ull;
}
// The camera's yaw and pitch deltas for this update: the mouse counts times TOTK_MOUSE_SENS times TOTK_MOUSE_DEG (MOUSE_DEG row, default 0.10
// degrees a count, range 0.025 to 0.275), in radians. Counts are taken once here.
static unsigned ml_deg_seen;
static double ml_deg = 0.10;
static double ml_deg_get(void) {
    unsigned ver = cfg_version();
    if (ml_deg_seen == ver + 1) return ml_deg;
    ml_deg_seen = ver + 1;
    double v = cfg_double("TOTK_MOUSE_DEG");
    ml_deg = v < 0.025 ? 0.025 : v > 0.275 ? 0.275 : v;
    return ml_deg;
}
void rt_za_mouse_look(Cpu *c) {
    if (!ml_on()) return;
    int32_t dx = 0, dy = 0;
    // Same source as the direct mouse sample: scripted MOUSE counts (TOTK_INPUT_SCRIPT) plus the device's counts.
    // Counts that arrive while the game window is not in front, or while a menu or dialogue blocks the camera, are
    // consumed and dropped (enabled = 0 zeroes them), so no delta is carried over into the next camera update.
    // A scripted run (TOTK_INPUT_SCRIPT) feeds its counts even when its window is not in front; the game's own window
    // focus governs real device counts.
    input_direct_mouse_sample(ikb_foreground() || getenv("TOTK_INPUT_SCRIPT") != NULL, &dx, &dy);
    ml_seen_ns = plat_now_ns();
    const double rad = ml_deg_get() * mouse_sens_get() * 3.14159265358979323846 / 180.0;
    float *add = (float *)(uintptr_t)(c->x[0] + 0x158);   // the camera's yaw delta; pitch delta is at +0x15c
    static int ml_log_n;
    float before0 = add[0], before1 = add[1];
    add[0] += (float)(-dx * rad);
    add[1] += (float)(dy * rad);
    if (ml_log_n < 300 && (dx || dy || ml_log_n < 20)) {
        ml_log_n++;
        rt_log("mouse look: call %d dx %d dy %d x0 %llx +158 %.5f->%.5f +15c %.5f->%.5f",
               ml_log_n, (int)dx, (int)dy, (unsigned long long)c->x[0],
               before0, add[0], before1, add[1]);
    }
}


// ---- walk key: the keyboard's stick samples scaled down while a key is held (TOTK_WALK_KEY, TOTK_WALK_SCALE)
// A keyboard key is all or nothing, so every keyboard-driven stick sample is +/-32767 and the game only ever sees a
// full tilt. Holding this key scales those two samples, which gives the half tilt a gamepad gets from its analog range,
// so the keyboard can walk as well as run. yuzu and eden do the same with their modifier and modifier_scale settings.
// Only the keyboard is scaled: the gamepad's axes and the mouse camera sample their own values.
static int walk_key = KEY_NONE;        // TOTK_WALK_KEY as a KEY_*, KEY_NONE = off; live (cfg_version)
static float walk_scale = 0.51f;       // TOTK_WALK_SCALE, 0.2 to 0.9; live (cfg_version)
static unsigned walk_seen = ~0u;

// The ini takes the key names the Controls tab writes; a hand-written line may spell them in any case.
static int name_matches(const char *name, const char *key) {
    for (; *name && *key; name++, key++) {
        unsigned char a = (unsigned char)*name, b = (unsigned char)*key;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return *name == *key;
}

static void walk_get(void) {
    unsigned ver = cfg_version();
    if (ver == walk_seen) return;
    walk_seen = ver;
    const char *name = cfg_value("TOTK_WALK_KEY");   // "none" (the default) turns the key off
    int key = KEY_NONE;
    if (*name && !name_matches(name, "none")) {
        for (int k = KEY_A; k < KEY_COUNT && key == KEY_NONE; k++)
            if (input_key_name(k) && name_matches(name, input_key_name(k))) key = k;
        if (key == KEY_NONE) rt_log("input: walk_key: unknown key '%s', the keyboard sticks keep their full tilt", name);
    }
    // 0.51 rather than 0.5: a keyboard sample is 32767, and 32767 * 0.5 = 16383 falls one short of stick_bits'
    // STICK_DIR (16384), which would leave the game's stick-direction bits clear while the walk key is held. The value
    // in the settings table carries that default; this code only rejects what the table's range does not allow.
    const char *sv = cfg_value("TOTK_WALK_SCALE");
    char *end;
    double d = strtod(sv, &end);
    double s = end == sv || *end || !(d >= 0.2 && d <= 0.9) ? strtod(cfg_meta("TOTK_WALK_SCALE")->def, NULL) : d;
    if (key != walk_key || (float)s != walk_scale) {
        walk_key = key;
        walk_scale = (float)s;
        rt_log("input: walk key %s, keyboard sticks at %.0f%% of their tilt (mouse and gamepad unchanged)",
               key != KEY_NONE ? input_key_name(key) : "off", s * 100);
    }
}

// The mouse as the right stick, while the mouse look does not take it. Under `lock`.
static void mouse_camera(int32_t out[2]) {
    static uint64_t frame = ~0ull, t0;
    static int32_t held[2];
    uint64_t now = plat_now_ns();
    int32_t dx, dy;
    if (!ikb_captured()) {
        ikb_mouse_take(&dx, &dy);
        held[0] = held[1] = 0;
        frame = ~0ull;
    } else {
        uint64_t fr = __atomic_load_n(&gfx_counters.frames, __ATOMIC_RELAXED);
        double age = frame == ~0ull ? 0 : (double)(now - t0) / 1e9;
        if (fr != frame) {
            double dt = age < 0.004 ? 0.004 : age > 0.1 ? 0.1 : age;
            if (ml_active(now)) {
                // Mouse look: the gameplay camera takes the counts itself (rt_za_mouse_look); no stick from the mouse.
                held[0] = held[1] = 0;
            } else {
                ikb_mouse_take(&dx, &dy);
                input_mouse_stick(dx, dy, dt, mouse_sens_get(), held);
                flick_feed(dx, dy, now);
            }
            frame = fr;
            t0 = now;
        } else if (age > 0.1) {
            held[0] = held[1] = 0;   // frames stopped: do not hold a deflection
        }
    }
    double x = held[0], y = held[1], len = sqrt(x * x + y * y);
    if (len > STICK_MAX) x *= STICK_MAX / len, y *= STICK_MAX / len;
    out[0] = (int32_t)lround(x);
    out[1] = (int32_t)lround(y);
}

static float stick_dead[2] = {-1, -1};     // input_pad_deadzone of the left and right stick; live (cfg_version)
static unsigned stick_dead_seen;

static float stick_dead_get(int s) {
    unsigned ver = cfg_version();
    if (stick_dead[0] < 0 || ver != stick_dead_seen) {
        stick_dead_seen = ver;
        stick_dead[0] = input_pad_deadzone(0);
        stick_dead[1] = input_pad_deadzone(1);
    }
    return stick_dead[s];
}

// One gamepad stick through the dead zone; SDL's Y grows downwards, the Switch's upwards.
static void stick(int16_t ax, int16_t ay, float dead, int32_t out[2]) {
    input_pad_stick(ax, -(int32_t)ay, dead, out);
}

static void gp_log(const char *line) { rt_log("input: %s", line); }

// Under lock: the layout of the gamepad in snapshot n, picked again when a setting or the gamepad changed; logs each change.
static int pad_layout_get(const PadNow *n) {
    unsigned ver = cfg_version();
    if (pad_layout >= 0 && ver == pad_layout_seen && n->generation == pad_layout_gen) return pad_layout;
    pad_layout_seen = ver;
    pad_layout_gen = n->generation;
    int was = pad_layout;
    const char *set = cfg_value("TOTK_PAD_LAYOUT");
    pad_layout = input_pad_layout_pick(set, n->prof.east_a);
    if (pad_layout != was)
        rt_log("input: gamepad layout %s (pad_layout = %s)", pad_layout == PAD_LAYOUT_XBOX ? "xbox" : "nintendo", set);
    plat_xchg32(&pad_layout_shown, pad_layout);
    return pad_layout;
}

// The TOTK_BIND_* values last applied, one per line; the tables are built again when one changes (the menu's remapping rows write
// them while the game runs). Under lock.
static unsigned binds_seen = ~0u;
static char binds_applied[4096];

static void binds_refresh(void) {
    unsigned v = cfg_version();
    if (v == binds_seen) return;
    binds_seen = v;
    char now[sizeof binds_applied];
    size_t len = 0;
    for (int a = 0; a < ACTION_COUNT; a++) {
        char var[32];
        snprintf(var, sizeof var, "TOTK_BIND_%s", input_action_name(a));
        const char *s = cfg_get(var);
        len += (size_t)snprintf(now + len, len < sizeof now ? sizeof now - len : 0, "%s\n", s ? s : "");
    }
    if (!strcmp(now, binds_applied)) return;
    memcpy(binds_applied, now, sizeof now);
    input_map_configure();
}

// TOTK_TEST_PAD=<lx>,<ly>,<rx>,<ry> (test runs): an SDL virtual gamepad whose sticks rest at these raw SDL axis values
// (-32768..32767, down is +y), attached before the first scan so it is the gamepad the game reads: drift and full
// deflection go through the same mapping and dead zone as a real pad.
static void test_pad_attach(void) {
    static SDL_Joystick *joy;   // kept open: a virtual joystick's axes are set through an open handle
    const char *e = cfg_get("TOTK_TEST_PAD");
    int v[4];
    if (!e || !*e) return;
    if (sscanf(e, "%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3]) != 4) {
        rt_log("input: TOTK_TEST_PAD=%s is not <lx>,<ly>,<rx>,<ry>; no test gamepad", e);
        return;
    }
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    d.naxes = SDL_GAMEPAD_AXIS_COUNT;
    d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    d.name = TEST_PAD_NAME;
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
    joy = id ? SDL_OpenJoystick(id) : NULL;
    if (!joy) {
        rt_log("input: test gamepad not attached (%s)", SDL_GetError());
        return;
    }
    static const SDL_GamepadAxis axes[4] = {SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, SDL_GAMEPAD_AXIS_RIGHTX,
                                            SDL_GAMEPAD_AXIS_RIGHTY};
    for (int i = 0; i < 4; i++)
        SDL_SetJoystickVirtualAxis(joy, axes[i], (Sint16)(v[i] < -32768 ? -32768 : v[i] > 32767 ? 32767 : v[i]));
    // A virtual trigger is a joystick axis whose 0 reads half pressed (past GP_TRIGGER_ON): rest them released
    SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    rt_log("input: test gamepad attached, sticks at %d,%d %d,%d", v[0], v[1], v[2], v[3]);
}

// Another program's window in front (TOTK_PAD_BACKGROUND = 0, the default): the gamepad stays connected, but is published
// with nothing pressed and the sticks centred, and its sensors are not fed. The game window is not SDL's on Windows, so
// SDL never drops the events for focus there (input_gamepad_sdl.c gp_hints). What is still held when the game is back in
// front does nothing until it is released. Rumble goes on. The virtual gamepad of a test run (TOTK_TEST_PAD) keeps
// playing: those runs have no focus by design. Following totk-pc-recomp 37eaa60 (MIT). Gamepad thread only.
static volatile int32_t pad_paused;   // read by the motion thread

static void pad_pause_apply(PadNow *n) {
    static int background;
    static unsigned seen = ~0u;
    static uint8_t held[PAD_COUNT];
    unsigned ver = cfg_version();
    if (ver != seen) seen = ver, background = cfg_bool("TOTK_PAD_BACKGROUND");
    int paused = !background && ikb_other_program() && !(n->ok && !strcmp(n->prof.name, TEST_PAD_NAME));
    plat_xchg32(&pad_paused, paused);
    input_pad_pause_gate(paused, n->pd, held, PAD_COUNT);
    if (paused) memset(n->ax, 0, sizeof n->ax);
}

static void pad_main(void *arg);

static void start(void) {
    binds_refresh();
    const char *e = cfg_get("TOTK_INPUT");
    if (e && !strcmp(e, "none")) { state = -1; rt_log("input: disabled (TOTK_INPUT=none)"); return; }
    gp_set_log(gp_log);
    gp_hints();
    if (!SDL_Init(SDL_INIT_GAMEPAD)) { state = -1; rt_log("input: SDL gamepad init failed (%s), keyboard only", SDL_GetError()); }
    else state = 1;
    if (state == 1) test_pad_attach();
    if (state == 1) {
        PadNow n;
        plat_mutex_lock(&sdl_lock);   // the gamepad thread does not run yet; taken for the rule
        gp_poll(&n, plat_now_ns() / 1000000u);
        plat_mutex_unlock(&sdl_lock);
        pad_pause_apply(&n);
        plat_mutex_lock(&snap_lock);
        pad_now = n;
        plat_mutex_unlock(&snap_lock);
        if (!n.ok) rt_log("input: no gamepad (keyboard only until one is connected)");
    }
    if (state == -1) state = 2;   // keyboard only
    else if (state == 1 && !pad_thread) {
        if (!plat_thread_spawn(pad_main, NULL, "gamepad", 0)) rt_fatal("input: cannot start the gamepad thread");
        pad_thread = 1;
    }
}

static void stick_bits(uint64_t *b, int32_t x, int32_t y, int first) {
    if (x < -STICK_DIR) *b |= 1ull << (first + 0);
    if (y > STICK_DIR) *b |= 1ull << (first + 1);
    if (x > STICK_DIR) *b |= 1ull << (first + 2);
    if (y < -STICK_DIR) *b |= 1ull << (first + 3);
}

// The shake key (B_SHAKE): the game detaches a part fused to what Ultrahand holds when the right stick swings left and
// right a few times. A press swings it for SHAKE_NS, holding keeps it swinging; each side lasts SHAKE_SIDE_NS, two
// frames at the game's 30 fps, so every side is read even at 20 fps. Returns the stick x, 0 while not shaking.
// Under lock.
#define SHAKE_NS 800000000ull
#define SHAKE_SIDE_NS 66666667ull
static int32_t shake_stick(int held) {
    static int was;
    static uint64_t from, until;
    uint64_t now = plat_now_ns();
    if (held && !was && now >= until) from = now;
    if (held && !was) until = now + SHAKE_NS;
    if (held && until < now) until = now;
    was = held;
    if (now >= until && !held) return 0;
    return (now - from) / SHAKE_SIDE_NS % 2 ? STICK_MAX : -STICK_MAX;
}

// Every 2 ms: read the gamepad and publish its state, and play a rumble the game asked for. The only thread that waits
// for SDL's device detection (see the top of the file). A rumble asked for another pad (one that went away since) is
// dropped; the pad that went away had its motors stopped when it closed (gp_close).
static void pad_main(void *arg) {
    (void)arg;
    for (;;) {
        PadNow n;
        plat_mutex_lock(&snap_lock);
        int req = rumble_req.pending;
        uint16_t lo = rumble_req.low, hi = rumble_req.high;
        uint32_t ms = rumble_req.ms, gen = rumble_req.gen;
        int trig = rumble_req.triggers;
        rumble_req.pending = 0;
        plat_mutex_unlock(&snap_lock);
        plat_mutex_lock(&sdl_lock);
        gp_poll(&n, plat_now_ns() / 1000000u);
        if (req && n.ok && gen == n.generation) gp_rumble(lo, hi, ms, trig);
        plat_mutex_unlock(&sdl_lock);
        pad_pause_apply(&n);
        plat_mutex_lock(&snap_lock);
        pad_now = n;
        plat_mutex_unlock(&snap_lock);
        if (!n.ok) plat_xchg32(&pad_layout_shown, -1);
        plat_wait_ns(2000000);
    }
}

// State 1: the open gamepad's inputs by position as the gamepad thread last read them; 0 without a connected gamepad.
static int pad_snapshot(PadNow *n) {
    plat_mutex_lock(&snap_lock);
    *n = pad_now;
    plat_mutex_unlock(&snap_lock);
    return n->ok;
}

// The pad's inputs by position and its generation (also without a pad).
static int pad_physical(uint8_t pd[PAD_COUNT], uint32_t *gen) {
    PadNow n;
    int ok = pad_snapshot(&n);
    *gen = n.generation;
    if (ok) memcpy(pd, n.pd, PAD_COUNT);
    return ok;
}

// Under lock, state 1: the open gamepad's buttons (Switch bits after TOTK_PAD_LAYOUT and the TOTK_BIND_* lines) and
// sticks; 0 without a connected gamepad.
static int pad_read(uint64_t *b, int32_t sl[2], int32_t sr[2]) {
    PadNow n;
    if (!pad_snapshot(&n)) return 0;
    *b |= input_map_pad_buttons(n.pd, pad_layout_get(&n));
    stick(n.ax[0], n.ax[1], stick_dead_get(0), sl);
    stick(n.ax[2], n.ax[3], stick_dead_get(1), sr);
    return 1;
}

int input_pad_stick_percent(double pct[2]) {
    int ok = 0;
    pct[0] = pct[1] = 0;
    PadNow n;
    plat_mutex_lock(&lock);
    int on = state == 1;
    plat_mutex_unlock(&lock);
    if (on && pad_snapshot(&n)) {   // the gamepad thread keeps the state fresh
        pct[0] = input_stick_percent(n.ax[0], n.ax[1]);
        pct[1] = input_stick_percent(n.ax[2], n.ax[3]);
        ok = 1;
    }
    return ok;
}

static void poll_merged(uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    uint64_t b = 0;
    int32_t sl[2] = {0, 0}, sr[2] = {0, 0};
    plat_mutex_lock(&lock);
    if (!state) start();
    if (state > 0) {
        binds_refresh();
        // The physical inputs of this poll, resolved to Switch actions by input_actions.c (pure, unit-tested).
        InputPhysicalState ph;
        memset(&ph, 0, sizeof ph);
        PadNow n;
        if (state == 1 && pad_snapshot(&n)) {
            ph.pad_connected = 1;
            memcpy(ph.pad, n.pd, sizeof ph.pad);
            memcpy(ph.pad_axes, n.ax, sizeof ph.pad_axes);
            ph.pad_dead[0] = stick_dead_get(0);
            ph.pad_dead[1] = stick_dead_get(1);
        }
        int fg = ikb_foreground();
        static int was_captured;
        if (!fg) was_captured = 0;   // the click that brings the window back is not the game's
        if (fg) {
            // Mouse buttons count only while the cursor is captured, and a button already held when the capture began
            // (the click that refocused the window) is ignored until it is released.
            static uint8_t mouse_ignore[KEY_COUNT];
            int cap = ikb_captured();
            ph.keys_on = 1;
            for (int k = 1; k < KEY_COUNT; k++) {
                ph.keys[k] = (uint8_t)ikb_down(k);
                if (k < KEY_MOUSE_L || k > KEY_MOUSE_X2) continue;
                if (cap && !was_captured) mouse_ignore[k] = ph.keys[k];
                if (!ph.keys[k]) mouse_ignore[k] = 0;
                if (!cap || mouse_ignore[k]) ph.keys[k] = 0;
            }
            was_captured = cap;
            walk_get();
            ph.walk_key = walk_key;
            ph.walk_scale = walk_scale;
            mouse_camera(ph.mouse_stick);
            ikb_wheel_take();   // the scroll wheel is unbound: its notches are dropped
        }
        InputActionState act;
        input_actions_resolve(&input_map, &ph, ph.pad_connected ? pad_layout_get(&n) : PAD_LAYOUT_XBOX, &act);
        b = act.buttons;
        sl[0] = act.sl[0], sl[1] = act.sl[1], sr[0] = act.sr[0], sr[1] = act.sr[1];
        if (fg) {
            int32_t shake = shake_stick(act.shake_held);
            if (shake) sr[0] = shake, sr[1] = 0;
        }
    }
    script_apply(&b, sl, sr);
    flick_zl = (b >> B_ZL & 1) && !(b >> B_ZR & 1);
    if (flick_zl) input_mouse_flick_stick(&flick, plat_now_ns(), sr);
    rec_apply(b, sl, sr);
    // Minus and Plus held together (gamepad or keys) open or close the menu and never reach the game
    static int combo_held;
    int32_t st[4] = {sl[0], sl[1], sr[0], sr[1]};
    // L3+R3 step the performance overlay (F10). Its latch is read before the menu gate clears the buttons: with the
    // menu open it still follows the clicks, so L3+R3 held while the menu closes is not a new press (totk ec60c44).
    // A press with the menu open does nothing.
    static int overlay_held;
    int menu_open = menu_is_open();
    int overlay = input_overlay_gate(&overlay_held, &b) && !menu_open;
    int toggle = input_menu_gate(&combo_held, menu_open, &b, st);
    sl[0] = st[0], sl[1] = st[1], sr[0] = st[2], sr[1] = st[3];
    plat_mutex_unlock(&lock);
    if (toggle) menu_toggle();
    if (overlay) menu_perf_cycle();
    stick_bits(&b, sl[0], sl[1], B_SL_LEFT);
    stick_bits(&b, sr[0], sr[1], B_SR_LEFT);
    *buttons = b; *lx = sl[0]; *ly = sl[1]; *rx = sr[0]; *ry = sr[1];
}

// Text entry (swkbd_*.c): while it is open the game reads no input, as behind the keyboard applet; after it closes
// the game reads none until every button and stick direction is released, so the press that closed it stays there.
// g_block: 0 off, 1 text entry open, 2 closed, waiting for the release. The cursor is released while it is open.
// When g_block and g_menu last went to 2 (plat_now_ns). The wait for the release ends after RELEASE_WAIT_NS even with
// something held: an input that never reads as released (a button another program holds down, a key whose release
// went to another window, a stick that rests outside its dead zone) would otherwise keep the game deaf until restart
// (#462, #494). A press that closed the menu is let go well within the wait; one still held after it is meant.
static volatile uint64_t g_block_closed, g_menu_closed;
#define RELEASE_WAIT_NS 1000000000ull

int input_cursor_allowed(void) {
    const char *in = cfg_get("TOTK_INPUT");
    return g_block != 1 && g_menu != 1 && mouse_sens_get() > 0 && !(in && !strcmp(in, "none"));
}

void input_block(int on) {
    if (!on) __atomic_store_n(&g_block_closed, plat_now_ns(), __ATOMIC_RELEASE);
    plat_xchg32(&g_block, on ? 1 : 2);
    ikb_cursor_update();
}

// The in-game menu (ui/menu.cpp) blocks the game's input the same way: g_menu 0 closed, 1 open, 2 closed, waiting for
// the release. The cursor is released while it is open, for the menu's mouse.
void input_menu(int open) {
    if (!open) __atomic_store_n(&g_menu_closed, plat_now_ns(), __ATOMIC_RELEASE);
    plat_xchg32(&g_menu, open ? 1 : 2);
    if (!open) ikb_menu_closed();   // the capture before Esc comes back
    ikb_cursor_update();
}

// 1 while flag (g_block, g_menu) blocks the game's input; state 2 ends at the first poll with nothing held, or with
// something still held RELEASE_WAIT_NS after closed. A stick axis counts as held as well: with the walk key the
// keyboard's sticks move part way without setting a direction bit, so a gate that watched the buttons alone would let
// that movement through the moment the menu or the text entry closes.
static int blocked(volatile int32_t *flag, volatile uint64_t *closed, const char *what, uint64_t buttons,
                   const int32_t *axes) {
    int32_t k = *flag;
    if (k != 2) return k != 0;
    int held = buttons != 0;
    for (int i = 0; i < 4; i++) held |= axes[i] != 0;
    if (held && plat_now_ns() - __atomic_load_n(closed, __ATOMIC_ACQUIRE) < RELEASE_WAIT_NS) return 1;
    if (plat_cas32(flag, 0, 2) != 2) return *flag != 0;   // reopened meanwhile
    if (held)
        rt_log("input: the %s closed 1 s ago and input is still held (buttons %#llx, sticks %d %d %d %d); the game "
               "gets it from now on", what, (unsigned long long)buttons, axes[0], axes[1], axes[2], axes[3]);
    return 0;
}

void input_poll(uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    poll_merged(buttons, lx, ly, rx, ry);
    const int32_t axes[4] = {*lx, *ly, *rx, *ry};
    int text = blocked(&g_block, &g_block_closed, "text entry", *buttons, axes),
        menu = blocked(&g_menu, &g_menu_closed, "menu", *buttons, axes);
    if (!text && !menu) return;
    *buttons = 0; *lx = *ly = *rx = *ry = 0;
}

void input_poll_ui(uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    poll_merged(buttons, lx, ly, rx, ry);
}

int input_pad_read(uint64_t *buttons, int32_t *lx, int32_t *ly) {
    uint64_t b = 0;
    int32_t sl[2] = {0, 0}, sr[2] = {0, 0};
    plat_mutex_lock(&lock);
    if (!state) start();
    if (state > 0) binds_refresh();
    int ok = state == 1 && pad_read(&b, sl, sr);
    plat_mutex_unlock(&lock);
    *buttons = b;
    *lx = sl[0];
    *ly = sl[1];
    return ok;
}

uint16_t rumble_motor(float a, float curve, float strength) {
    if (!(a > 0) || !(strength > 0)) return 0;
    float v = powf(a > 1 ? 1 : a, curve) * strength * 65535.0f + 0.5f;
    return v >= 65535.0f ? 65535 : (uint16_t)v;
}

int input_pad_layout(void) {
    return (int)plat_cas32(&pad_layout_shown, 0, 0);
}

int input_pad_label(int pad_id) {
    if (pad_id < PAD_SOUTH || pad_id > PAD_NORTH) return PAD_LABEL_NONE;
    PadNow n;
    return pad_snapshot(&n) ? n.prof.labels[pad_id - PAD_SOUTH] : PAD_LABEL_NONE;
}

int input_pad_profile(GpProfile *out, uint32_t *generation) {
    PadNow n;
    int ok = pad_snapshot(&n);
    *out = n.prof;
    *generation = n.generation;
    return ok;
}

int input_prompts_resolve(int prompts) {
    if (prompts != PROMPTS_AUTO) return prompts;
    plat_mutex_lock(&lock);
    if (!state) start();   // the first scan opens a gamepad that is already connected
    plat_mutex_unlock(&lock);
    GpProfile prof;
    uint32_t gen;
    if (!input_pad_profile(&prof, &gen)) return PROMPTS_PC;   // no gamepad open and connected now
    (void)gen;
    int south = input_pad_label(PAD_SOUTH);
    return south == PAD_LABEL_CROSS ? PROMPTS_PS : south == PAD_LABEL_B ? PROMPTS_NINTENDO : PROMPTS_XBOX;
}

void input_map_snapshot(InputMap *m) {
    plat_mutex_lock(&lock);
    if (!state) start();
    if (state > 0) binds_refresh();
    *m = input_map;
    plat_mutex_unlock(&lock);
}

int input_capture(int reset, int *id) {
    static uint8_t prev_k[KEY_COUNT], prev_p[PAD_COUNT];
    static int prev_esc;
    static uint32_t prev_gen;
    uint32_t gen = 0;
    uint8_t k[KEY_COUNT] = {0}, p[PAD_COUNT] = {0};
    int fg = ikb_foreground();
    for (int i = 1; i < KEY_COUNT; i++) k[i] = fg && ikb_down(i);
    int esc = fg && ikb_escape();
    plat_mutex_lock(&lock);
    if (!state) start();
    if (state == 1) pad_physical(p, &gen);
    plat_mutex_unlock(&lock);
    // Another pad (or none): what the new pad holds when it arrives is its start, as with reset
    if (gen != prev_gen) memcpy(prev_p, p, sizeof prev_p), prev_gen = gen;
    int got = INPUT_CAPTURE_NONE;
    if (!reset) {
        if (esc && !prev_esc) got = INPUT_CAPTURE_CANCEL;
        for (int i = 1; i < KEY_COUNT && !got; i++)
            if (k[i] && !prev_k[i]) got = INPUT_CAPTURE_KEY, *id = i;
        for (int i = 1; i < PAD_COUNT && !got; i++)
            if (p[i] && !prev_p[i]) got = INPUT_CAPTURE_PAD, *id = i;
    }
    memcpy(prev_k, k, sizeof k);
    memcpy(prev_p, p, sizeof p);
    prev_esc = esc;
    return got;
}

int input_rumble_triggers_enabled(void) {
    return cfg_bool("TOTK_RUMBLE_TRIGGERS");
}

int input_rumble(uint16_t low, uint16_t high, uint32_t ms) {
    int ok = 0;
    static int triggers = -1;
    static unsigned seen;
    if (triggers < 0 || seen != cfg_version()) seen = cfg_version(), triggers = input_rumble_triggers_enabled();
    plat_mutex_lock(&snap_lock);
    if (state == 1 && pad_now.ok && pad_now.prof.has_rumble) {   // played by the gamepad thread at its next round
        rumble_req.low = low, rumble_req.high = high, rumble_req.ms = ms, rumble_req.triggers = triggers;
        rumble_req.gen = pad_now.generation;
        rumble_req.pending = 1;
        ok = 1;
    }
    plat_mutex_unlock(&snap_lock);
    return ok;
}

// SDL gamepad sensor axes (SDL_sensor.h, a gamepad held in front of you): x to the right, y up out of the face (lying
// flat face up, +y points at the ceiling), z toward the player (out of the bottom edge). The accelerometer reads the
// push against gravity in m/s^2 (lying flat: y = +9.81); the gyro reads rad/s, counter-clockwise positive (right hand).
// Switch six-axis axes (nn::hid, as MacNativeGames' GCMotion feed and its Pro Controller HID path use them): x to the
// right, y toward the top edge (away from the player), z out of the face; acceleration as gravity reads (lying flat:
// z = -1 G). So Switch x = SDL x, Switch y = -SDL z, Switch z = SDL y: a rotation (right-handed to right-handed), so the
// gyro keeps its sense, while the acceleration is also negated (push -> gravity) and scaled to G.
void input_motion_axes(const float a[3], const float g[3], double acc[3], double gyro[3]) {
    acc[0] = -a[0] / SDL_STANDARD_GRAVITY;
    acc[1] = a[2] / SDL_STANDARD_GRAVITY;
    acc[2] = -a[1] / SDL_STANDARD_GRAVITY;
    gyro[0] = g[0];
    gyro[1] = -g[2];
    gyro[2] = g[1];
}

int input_motion_enabled(void) {
    static int on = -1;
    static unsigned seen;
    unsigned v = cfg_version();
    if (on < 0 || v != seen) {
        seen = v;
        on = cfg_bool("TOTK_MOTION");
    }
    return on;
}

// 250 Hz: the gamepads update (reports read, rumble expiry) and the newest gyro and accelerometer sample goes into the
// fusion. Without a gamepad with sensors, or with motion off (TOTK_MOTION=0, live), nothing is fed and the six-axis
// sensor reads at rest.
static void motion_main(void *arg) {
    (void)arg;
    for (;;) {
        plat_wait_ns(4000000);
        float a[3], g[3];
        uint32_t gen;
        static uint32_t fed_gen;
        plat_mutex_lock(&sdl_lock);   // the gamepad thread updates the devices
        int have = gp_motion_read(a, g, &gen);
        plat_mutex_unlock(&sdl_lock);
        if (!have || pad_paused || !input_motion_enabled()) continue;
        // Another pad: its orientation starts over instead of going on from the old pad's
        if (gen != fed_gen) fed_gen = gen, motion_restart(motion_global());
        double acc[3], gyro[3];
        input_motion_axes(a, g, acc, gyro);
        motion_feed(motion_global(), acc, gyro, kern_now_ns());
    }
}

void input_motion_start(void) {
    plat_mutex_lock(&lock);
    if (!state) start();
    if (!motion_thread) {
        if (!input_motion_enabled()) rt_log("input: motion off (TOTK_MOTION=0); it can be turned on while the game runs");
        if (state != 1) motion_thread = -1;
        else {
            if (!plat_thread_spawn(motion_main, NULL, "motion", 0)) rt_fatal("input: cannot start the motion thread");
            motion_thread = 1;
        }
    }
    plat_mutex_unlock(&lock);
}
