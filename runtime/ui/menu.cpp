// The in-game menu core: Dear ImGui state, the event queue the window adapter fills, gamepad navigation, the Vulkan back
// end on our device and the menu's pages. Free of any window system (menu.h). ImGui runs on the present path only,
// under gfx_present.c's present lock; the event functions only queue.
//
// The Vulkan set-up follows LAS Recomp's runtime/nvn/vulkan/imgui_glue.cpp (https://github.com/peiikai/LASRecomp @
// da35b83a9611d046a9a681aae668d7085954d37f, MIT, Copyright (c) 2026 Peiikai): dynamic rendering into the swapchain
// image, an internal descriptor pool, vertex buffers rotated over more frames than are in flight.
//
// The look (colours, rounding, the tab bar with L / R and Q / E, the window over a dimmed game) follows
// SavageWindRecomp's runtime/ui/menu.mm (https://github.com/Revivedx/SavageWindRecomp @
// 575ad88e02f9a89a9a885d90039d48af33c982f4, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors,
// Copyright (c) 2026 Peiikai); the pages are rows of option_rows.cpp.
#include <atomic>
#include <thread>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "imgui.h"
#include "imgui_internal.h"   // SetFocusID, NavCursorVisible
#include "backends/imgui_impl_vulkan.h"
// A private copy of stb_truetype, the parser Dear ImGui builds its font atlas with, to check a system font before the
// atlas gets it (font_usable). Its asserts only mark the font bad here.
static int g_font_bad;
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_assert(x) ((x) ? (void)0 : (void)(g_font_bad = 1))
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "imstb_truetype.h"
#pragma clang diagnostic pop
#include "ui/binds_page.h"
#include "ui/option_rows.h"

extern "C" {
#include "rebuild.h"
#include "cfg.h"
#include "fs.h"
#include "input.h"
#include "input_map.h"
#include "ov.h"
#include "swkbd.h"
#include "mods.h"
#include "perfmon.h"
#include "platform/platform.h"
#include "sysinfo.h"
#include "ui/menu.h"
#include "ui_icons.h"
#include "ui_text.h"
#include "vk_slfg.h"
// host.h and vk.h pull in cpu.h, which is C only: the functions the menu needs from them, as declared there.
void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void vk_queue_lock(void);
void vk_queue_unlock(void);
void res_sizes(unsigned out[2], unsigned scene[2]);
double frame_step_limit_hz(void);
int za_highfps_active(void);
extern const int rt_game_version;
extern const char rt_port_version[];
int playtime_get(uint64_t *total_s, uint64_t *session_s);   // playtime.c
}

// Roboto Medium (Apache-2.0, ui/fonts/LICENSE-Roboto.txt) with Latin and Cyrillic glyphs.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"   // #embed in C++
static const unsigned char roboto_ttf[] = {
#embed "fonts/Roboto-Medium.ttf"
};
#pragma clang diagnostic pop

// ---- open state, any thread
static std::atomic<int> g_open;     // the menu is open
static std::atomic<int> g_reset;    // opened or closed since the last laid-out frame: drop stale input
static std::atomic<int> g_kbd;   // the name entry (swkbd): 0 closed, 1 open, 2 OK, 3 cancelled

// g_open, the input block and the log line change together under open_lock, so they cannot disagree when the window thread
// (F1, Esc), the polling thread (combo) and the present path (Continue, B) race.
static PlatMutex open_lock = PLAT_MUTEX_INIT;

// want 0 or 1 sets the state; -1 flips it. Returns the new state.
static int change_open(int want) {
    plat_mutex_lock(&open_lock);
    int open = want < 0 ? !g_open.load() : want;
    if (g_open.load() != open) {
        g_open.store(open);
        g_reset.store(1);
        input_menu(open);
        rt_log("menu: %s", open ? "open" : "closed");
    }
    plat_mutex_unlock(&open_lock);
    return open;
}

static void set_open(int open) { change_open(open); }

static int g_failed_flag();
extern "C" int menu_is_open(void) { return g_open.load(std::memory_order_relaxed); }
extern "C" void menu_toggle(void) {
    if (!g_failed_flag() && g_kbd.load() != 1) change_open(-1);   // (not under the name entry: Plus is its OK)
}

// ---- events from the window adapter, queued while the menu is open; the present path hands them to ImGui
enum { EV_KEY, EV_POS, EV_BUTTON, EV_WHEEL, EV_FOCUS, EV_CHAR, EV_MAX = 256 };
struct Ev { int type, a, b; float x, y; };
static PlatMutex ev_lock = PLAT_MUTEX_INIT;
static Ev ev_q[EV_MAX];
static int ev_n;

static void push(Ev e) {
    if (!menu_is_open() && g_kbd.load() != 1) return;
    plat_mutex_lock(&ev_lock);
    if (e.type == EV_POS && ev_n && ev_q[ev_n - 1].type == EV_POS) ev_q[ev_n - 1] = e;   // only the newest position
    else if (ev_n < EV_MAX) ev_q[ev_n++] = e;
    plat_mutex_unlock(&ev_lock);
}

extern "C" void menu_event_key(int key, int down) { push({EV_KEY, key, down, 0, 0}); }
extern "C" void menu_event_mouse_pos(float x, float y) { push({EV_POS, 0, 0, x, y}); }
extern "C" void menu_event_mouse_button(int button, int down) { push({EV_BUTTON, button, down, 0, 0}); }
extern "C" void menu_event_wheel(float dx, float dy) { push({EV_WHEEL, 0, 0, dx, dy}); }
extern "C" void menu_event_focus(int focused) { push({EV_FOCUS, focused, 0, 0, 0}); }
extern "C" void menu_event_char(unsigned unit) { push({EV_CHAR, (int)unit, 0, 0, 0}); }
extern "C" int menu_kbd_open(void) { return g_kbd.load(std::memory_order_relaxed) == 1; }
static std::atomic<int> g_last_pad;   // the last input was a pad button (hints, Xbox / PS labels), else keyboard / mouse

static void drain_events(ImGuiIO &io) {
    Ev q[EV_MAX];
    plat_mutex_lock(&ev_lock);
    int n = ev_n;
    for (int i = 0; i < n; i++) q[i] = ev_q[i];
    ev_n = 0;
    plat_mutex_unlock(&ev_lock);
    for (int i = 0; i < n; i++) {
        const Ev &e = q[i];
        switch (e.type) {
        case EV_KEY:
            // ImGui reads io.KeyCtrl from the modifier key, not from the Ctrl key itself
            if (e.a == ImGuiKey_LeftCtrl) io.AddKeyEvent(ImGuiMod_Ctrl, e.b != 0);
            io.AddKeyEvent((ImGuiKey)e.a, e.b != 0);
            if (e.b) g_last_pad = 0;
            break;
        case EV_POS: io.AddMousePosEvent(e.x, e.y); break;
        case EV_BUTTON: io.AddMouseButtonEvent(e.a, e.b != 0); if (e.b) g_last_pad = 0; break;
        case EV_WHEEL: io.AddMouseWheelEvent(e.x, e.y); break;
        case EV_FOCUS: io.AddFocusEvent(e.a != 0); break;
        case EV_CHAR: io.AddInputCharacterUTF16((ImWchar16)e.a); break;
        }
    }
}

// ---- gamepad navigation: the Switch buttons of our SDL3 gamepad to ImGui's gamepad keys. Nintendo layout: A (east)
// activates, B (south) cancels.
static const struct { int bit; ImGuiKey key; } pad_keys[] = {
    {B_PLUS, ImGuiKey_GamepadStart}, {B_A, ImGuiKey_GamepadFaceDown}, {B_B, ImGuiKey_GamepadFaceRight}, {B_X, ImGuiKey_GamepadFaceUp},
    {B_Y, ImGuiKey_GamepadFaceLeft}, {B_L, ImGuiKey_GamepadL1}, {B_R, ImGuiKey_GamepadR1},
    {B_ZL, ImGuiKey_GamepadL2}, {B_ZR, ImGuiKey_GamepadR2}, {B_LEFT, ImGuiKey_GamepadDpadLeft},
    {B_UP, ImGuiKey_GamepadDpadUp}, {B_RIGHT, ImGuiKey_GamepadDpadRight}, {B_DOWN, ImGuiKey_GamepadDpadDown},
};
static uint64_t pad_prev;   // buttons at the last frame; a button held when the menu opened counts once released
static int stick_dir = -1;  // the D-pad button the left stick holds, -1 none

// The left stick moves the cursor as the D-pad does (ImGui's own stick handling only scrolls the page): past half way
// it holds the D-pad direction of its larger axis, kept until that axis falls under 0.35; ImGui repeats a held one.
static int stick_to_dpad(int32_t lx, int32_t ly) {
    float x = lx / 32767.0f, y = ly / 32767.0f;   // y up
    float along = stick_dir == B_LEFT ? -x : stick_dir == B_RIGHT ? x : stick_dir == B_UP ? y : stick_dir == B_DOWN ? -y : 0;
    if (stick_dir >= 0 && along > 0.35f) return stick_dir;
    if (fmaxf(fabsf(x), fabsf(y)) < 0.5f) return -1;
    return fabsf(x) > fabsf(y) ? (x < 0 ? B_LEFT : B_RIGHT) : (y > 0 ? B_UP : B_DOWN);
}

static void pad_events(ImGuiIO &io, int reset) {
    uint64_t b;
    int32_t lx, ly;
    int have = input_pad_read(&b, &lx, &ly);
    if (have) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    else io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    stick_dir = stick_to_dpad(lx, ly);
    if (stick_dir >= 0) b |= 1ull << stick_dir;
    if (reset) {
        pad_prev = b;
        return;
    }
    for (const auto &k : pad_keys) {
        uint64_t m = 1ull << k.bit;
        if ((b ^ pad_prev) & m) { io.AddKeyEvent(k.key, (b & m) != 0); if (b & m) g_last_pad = 1; }
    }
    pad_prev = b;
}

// ---- ImGui and its Vulkan back end (present path)
static int g_ctx_ok;              // context made
static std::atomic<int> g_failed; // set-up failed for good (the menu stays closed)
static int g_failed_flag() { return g_failed.load(std::memory_order_relaxed); }
static int g_vk_ok;               // back end initialised for g_vk_fmt
static VkFormat g_vk_fmt;
static float g_font_scale;        // the scale of the uploaded font atlas; 0 when none is uploaded
static float g_style_scale;       // the scale the style was last sized for
static ImGuiStyle g_base_style;   // the menu's style at 1080 lines
static uint64_t g_last_ns;
static uint64_t g_cost_ns, g_cost_frames;   // CPU time of layout and recording while open, logged per 600 frames

// Sizes are tuned for 1080 lines and follow the window's height. Under 720 lines at 100% display scale they stay at the
// 720 size; that floor grows with the window's DPI, so a small window on a 150% or 200% display (sizes are physical
// pixels) still gets text as large as the display scale asks for.
static float menu_scale(uint32_t h) {
    float least = 720.0f * (float)gfx_window_dpi() / 96.0f;
    return ((float)h >= least ? (float)h : least) / 1080.0f;
}

// Lumen Recast's colours (the launcher's palette): dark navy panels, gold for the selected tab and the main button,
// a white focus outline that shows on gold and dark alike. Layout and sizes are SavageWindRecomp's.
static void style_init(ImGuiStyle &s) {
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 14; s.FrameRounding = 8; s.GrabRounding = 8; s.TabRounding = 8; s.ChildRounding = 10;
    s.WindowPadding = ImVec2(28, 22); s.FramePadding = ImVec2(14, 8); s.ItemSpacing = ImVec2(14, 12);
    s.WindowBorderSize = 0; s.ScrollbarSize = 18;
    ImVec4 *c = s.Colors;
    ImVec4 gold(0.89f, 0.72f, 0.36f, 1), hover(0.17f, 0.20f, 0.27f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.071f, 0.106f, 0.96f);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_Text] = ImVec4(0.93f, 0.91f, 0.87f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.56f, 0.59f, 0.65f, 1);
    c[ImGuiCol_Button] = ImVec4(0.11f, 0.13f, 0.18f, 1);
    c[ImGuiCol_ButtonHovered] = hover;
    c[ImGuiCol_ButtonActive] = ImVec4(0.22f, 0.26f, 0.34f, 1);
    c[ImGuiCol_Tab] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TabHovered] = hover;
    c[ImGuiCol_TabSelected] = gold;
    c[ImGuiCol_TabSelectedOverline] = gold;
    c[ImGuiCol_TabDimmedSelected] = gold;
    c[ImGuiCol_NavCursor] = ImVec4(1, 1, 1, 0.95f);
    c[ImGuiCol_Separator] = ImVec4(0.17f, 0.20f, 0.27f, 1);
    c[ImGuiCol_TabSelectedOverline] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.13f, 0.18f, 1);
    c[ImGuiCol_FrameBgHovered] = hover;
    c[ImGuiCol_FrameBgActive] = ImVec4(0.22f, 0.26f, 0.34f, 1);
    c[ImGuiCol_CheckMark] = gold;
    c[ImGuiCol_SliderGrab] = gold;
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.96f, 0.81f, 0.48f, 1);
    c[ImGuiCol_Header] = ImVec4(0.14f, 0.17f, 0.23f, 1);
    c[ImGuiCol_HeaderHovered] = hover;
    c[ImGuiCol_HeaderActive] = ImVec4(0.22f, 0.26f, 0.34f, 1);
    c[ImGuiCol_PopupBg] = ImVec4(0.07f, 0.09f, 0.13f, 0.98f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.25f, 0.29f, 0.37f, 1);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.28f);
}

static void make_context(void) {
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendPlatformName = "totk_menu";
    style_init(g_base_style);
    ImGui::GetStyle() = g_base_style;
    g_ctx_ok = 1;
}

static void vk_down(void) {
    if (!g_vk_ok) return;
    ImGui_ImplVulkan_Shutdown();
    g_vk_ok = 0;
    g_font_scale = 0;
}

static int vk_up(const MenuTarget *t) {
    if (g_vk_ok && g_vk_fmt == t->format) return 1;
    if (g_vk_ok) {   // the swapchain changed format: pipelines for the new one
        vk_queue_lock();
        vkQueueWaitIdle(t->queue);
        vk_queue_unlock();
        vk_down();
    }
    ImGui_ImplVulkan_InitInfo ii = {};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = t->instance;
    ii.PhysicalDevice = t->phys;
    ii.Device = t->device;
    ii.QueueFamily = t->queue_family;
    ii.Queue = t->queue;
    ii.DescriptorPoolSize = 16;
    ii.MinImageCount = 2;
    ii.ImageCount = 4;   // vertex buffers rotate per recorded frame: more than gfx_present.c's 2 frames in flight
    ii.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ii.UseDynamicRendering = true;
    g_vk_fmt = t->format;
    ii.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    ii.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_vk_fmt;
    if (!ImGui_ImplVulkan_Init(&ii)) return 0;
    g_vk_ok = 1;
    return 1;
}

// Roboto Medium (Latin, Cyrillic, dashes and quotes) at 26 px per 1080 lines, with the glyphs of the Japanese, Korean
// and Chinese language names merged in from a system font when there is one (each language is named in its own script).
// A catalog row also holds menu text (Simplified Chinese), so every string of the row goes into the builder: the merged
// font must cover the whole menu of that language, not only its name. Made again when the window height changes; the old
// texture goes after the queue is idle (CreateFontsTexture).
static const ImWchar kRanges[] = {0x0020, 0x00FF, 0x0400, 0x052F, 0x2010, 0x2027, 0};
static const struct { const char *lang; UiTextId name; } kCjk[] = {
    {"ja", UI_MENU_LANGNAME_JA}, {"ko", UI_MENU_LANGNAME_KO}, {"zh-Hans", UI_MENU_LANGNAME_ZH_HANS},
    {"zh-Hant", UI_MENU_LANGNAME_ZH_HANT},
};

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// 1 when Dear ImGui can take this font file: more than the 100 bytes AddFontFromMemoryTTF asserts on, every table of its
// directory inside the file (stb_truetype reads tables without bounds checks, so a cut-off file faults when the glyphs
// are made), and stb_truetype parses it. ImGui asserts on a font it cannot parse, and an assert ends the process with
// 0xc0000409 and no line in the log.
static int font_usable(const uint8_t *d, uint64_t n) {
    if (!d || n <= 100 || n > INT_MAX) return 0;
    int off = stbtt_GetFontOffsetForIndex(d, 0);
    if (off < 0 || (uint64_t)off + 12 > n) return 0;
    uint32_t tables = (uint32_t)d[off + 4] << 8 | d[off + 5];
    if ((uint64_t)off + 12 + 16ull * tables > n) return 0;
    for (uint32_t i = 0; i < tables; i++) {
        const uint8_t *r = d + off + 12 + 16 * i;
        if ((uint64_t)be32(r + 8) + be32(r + 12) > n) return 0;
    }
    stbtt_fontinfo fi;
    g_font_bad = 0;
    return stbtt_InitFont(&fi, d, off) && !g_font_bad;
}

extern "C" int menu_font_check(void) {
    uint64_t n = sizeof roboto_ttf;
    uint8_t *bad = (uint8_t *)malloc(n);
    if (!bad) return 0;
    memcpy(bad, roboto_ttf, n);
    uint32_t tables = (uint32_t)bad[4] << 8 | bad[5];
    for (uint32_t i = 0; i < tables; i++)
        if (!memcmp(bad + 12 + 16 * i, "cmap", 4)) memset(bad + 12 + 16 * i, 0, 4);   // no character map
    int ok = font_usable(roboto_ttf, n) && !font_usable(roboto_ttf, 4096) && !font_usable(roboto_ttf, 100) &&
             !font_usable(bad, n);
    memset(bad, 0, 4);             // an unknown font tag
    ok = ok && !font_usable(bad, n);
    free(bad);
    return ok;
}

// The glyphs of every string of a catalog row (ui_text_visit), for the font that draws that language.
static void add_row_glyphs(void *ctx, const char *text) {
    static_cast<ImFontGlyphRangesBuilder *>(ctx)->AddText(text);
}

static int fonts_up(float scale) {
    enum { N = sizeof kCjk / sizeof *kCjk };
    ImFontAtlas *fa = ImGui::GetIO().Fonts;
    fa->Clear();
    ImFontConfig fc;
    fc.FontDataOwnedByAtlas = false;
    fa->AddFontFromMemoryTTF((void *)roboto_ttf, (int)sizeof roboto_ttf, 26.0f * scale, &fc, kRanges);
    uint8_t *data[N] = {};
    ImVector<ImWchar> ranges[N];
    int merged = 0;
    for (int i = 0; i < N; i++) {
        char path[512];
        uint64_t size = 0;
        if (!plat_font_path(kCjk[i].lang, path, sizeof path) || !(data[i] = plat_file_read(path, &size))) continue;
        if (!font_usable(data[i], size)) {
            rt_log("menu: system font %s left out: the font parser cannot read it (%llu bytes)", path,
                   (unsigned long long)size);
            free(data[i]);
            data[i] = NULL;
            continue;
        }
        merged++;
        ImFontGlyphRangesBuilder b;
        b.AddText(ui_text_in("en", kCjk[i].name));
        ui_text_visit(kCjk[i].lang, add_row_glyphs, &b);
        // Text the menu shows that no catalog row holds: a mod's folder name, read from disk at runtime. Its glyphs
        // would otherwise fall back to the missing-glyph box.
        for (int k = 0; k < mods_count(); k++)
            if (const ModInfo *mi = mods_at(k); mi) b.AddText(mi->name);
        b.BuildRanges(&ranges[i]);
        ImFontConfig mc;
        mc.MergeMode = true;
        mc.FontDataOwnedByAtlas = false;
        fa->AddFontFromMemoryTTF(data[i], (int)size, 26.0f * scale, &mc, ranges[i].Data);
    }
    vk_queue_lock();   // the upload submits on the queue and waits for it
    int ok = ImGui_ImplVulkan_CreateFontsTexture();
    vk_queue_unlock();
    fa->ClearInputData();   // the glyphs are in the texture: the font files and the pixels are not needed again
    fa->ClearTexData();
    for (uint8_t *d : data) free(d);
    rt_log("menu: font atlas at %.1f px, language names from %d of %d system fonts", 26.0f * scale, merged, (int)N);
    g_font_scale = ok ? scale : 0;
    return ok;
}

extern "C" void menu_vk_release(void) {
    if (g_ctx_ok) vk_down();
}

// ---- test hooks
// TOTK_MENU_TEST=<frame>[:<frames per page>]: at that presented frame the menu opens on its first tab; each tab stays
// <frames per page> frames (default 30) and its last frame's swapchain image goes to TOTK_MENU_TEST_DIR (default: the
// working directory) as menu-test-<frame>-<page>.png; after the last tab the menu closes.
// TOTK_MENU_TEST_SET=<frame>:<key>=<value>[,<key>=<value>...][;<frame>:...]: cfg_set of each key (TOTK_ prefix
// optional) at that presented frame; changes live settings with no input, menu open or not. lumen.ini is written only by
// the pseudo-key SAVE=1 (cfg_save, as a row change does; a failed write shows the menu's save note). SEARCH=<query> puts
// a query in the search field of the open menu.
enum { TAB_SCREEN, TAB_GAME, TAB_SOUND, TAB_CONTROLS, TAB_MENU, TAB_ADVANCED, TAB_MODS, TAB_COUNT };
enum { TEST_PAGE_FRAMES = 30, TEST_SETS = 16 };
struct TestSet { uint64_t frame; char key[64], value[64]; };
static struct {
    int parsed;
    uint64_t at;          // TOTK_MENU_TEST frame; 0 none
    uint64_t per_page;
    uint64_t opened;      // the frame the hook opened the menu; 0 not yet
    int page;             // the tab being shot; -1 none
    TestSet sets[TEST_SETS];
    int n_sets, next_set; // TOTK_MENU_TEST_SET, in frame order
} g_test = {0, 0, 0, 0, -1, {}, 0, 0};

static void test_parse(void) {
    g_test.parsed = 1;
    if (const char *e = cfg_get("TOTK_MENU_TEST")) {
        long long at = atoll(e), per = 0;
        if (const char *c = strchr(e, ':')) per = atoll(c + 1);
        g_test.at = at > 0 ? (uint64_t)at : 0;
        g_test.per_page = per > 0 ? (uint64_t)per : TEST_PAGE_FRAMES;
    }
    const char *s = cfg_get("TOTK_MENU_TEST_SET");
    while (s && *s) {   // groups "<frame>:<key>=<value>,..." separated by ';'
        char *end;
        unsigned long long f = strtoull(s, &end, 10);
        if (*end != ':') break;
        s = end + 1;
        while (*s && *s != ';' && g_test.n_sets < TEST_SETS) {
            size_t n = strcspn(s, ",;");
            const char *eq = (const char *)memchr(s, '=', n);
            if (eq) {
                TestSet &t = g_test.sets[g_test.n_sets++];
                t.frame = f;
                int kn = (int)(eq - s), vn = (int)(s + n - eq - 1);
                snprintf(t.key, sizeof t.key, "%s%.*s", strncmp(s, "TOTK_", 5) ? "TOTK_" : "", kn, s);
                snprintf(t.value, sizeof t.value, "%.*s", vn, eq + 1);
            }
            s += n;
            if (*s == ',') s++;
        }
        while (*s && *s != ';') s++;
        if (*s == ';') s++;
    }
    if (g_test.at || g_test.n_sets)
        rt_log("menu: test hook: open at frame %llu, %llu frames per page, %d settings changes",
               (unsigned long long)g_test.at, (unsigned long long)g_test.per_page, g_test.n_sets);
}

static char g_search[96];   // the query of the menu's search field (below)
static void test_apply_sets(uint64_t frame) {
    for (; g_test.next_set < g_test.n_sets && g_test.sets[g_test.next_set].frame <= frame; g_test.next_set++) {
        const TestSet &t = g_test.sets[g_test.next_set];
        rt_log("menu: test hook: frame %llu: %s=%s", (unsigned long long)frame, t.key, t.value);
        if (!strcmp(t.key, "TOTK_SAVE")) rt_log("menu: test hook: cfg_save %s", cfg_save() ? "wrote" : "failed");
        else if (!strcmp(t.key, "TOTK_SEARCH")) snprintf(g_search, sizeof g_search, "%s", t.value);
        else cfg_set(t.key, t.value);
    }
}

// ---- the lists the Screen and Game tabs build
enum { MAX_GPUS = 8 };
static char g_gpu_names[MAX_GPUS][VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
static int g_gpu_n = -1;   // -1: not listed yet

// The Vulkan devices in vkEnumeratePhysicalDevices order, which TOTK_GPU_INDEX counts in (vk_device.c pick_device).
static void list_gpus(VkInstance inst) {
    if (g_gpu_n >= 0) return;
    VkPhysicalDevice pd[MAX_GPUS];
    uint32_t n = MAX_GPUS;
    if (vkEnumeratePhysicalDevices(inst, &n, pd) < 0) n = 0;   // VK_INCOMPLETE keeps the first MAX_GPUS
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        snprintf(g_gpu_names[i], sizeof g_gpu_names[i], "%s", p.deviceName);
    }
    g_gpu_n = (int)n;
}

// Window sizes: the common 16:9 sizes that fit the monitor, the 1920x1080 default and the current size.
static const int kSizes[][2] = {{1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3200, 1800},
                                {3840, 2160}};
enum { MAX_SIZES = sizeof kSizes / sizeof *kSizes + 1 };

static void row_window_size(void) {
    int sz[MAX_SIZES][2], n = 0, mw = 0, mh = 0, cw = 0, ch = 0;
    int have = gfx_window_monitor_size(&mw, &mh);
    int cur_ok = sscanf(cfg_value("TOTK_WINDOW_SIZE"), "%dx%d", &cw, &ch) == 2;
    bool listed = false;
    for (size_t i = 0; i < sizeof kSizes / sizeof *kSizes; i++) {
        int w = kSizes[i][0], h = kSizes[i][1];
        bool cur = cur_ok && w == cw && h == ch;
        if (have && (w > mw || h > mh) && !cur && !(w == 1920 && h == 1080)) continue;
        listed |= cur;
        sz[n][0] = w, sz[n][1] = h, n++;
    }
    if (cur_ok && !listed) {   // the current size where its area puts it
        int at = n;
        while (at > 0 && (long)sz[at - 1][0] * sz[at - 1][1] > (long)cw * ch) at--;
        memmove(sz[at + 1], sz[at], sizeof sz[0] * (n - at));
        sz[at][0] = cw, sz[at][1] = ch, n++;
    }
    char vals[MAX_SIZES][24], shown[MAX_SIZES][32];
    const char *pv[MAX_SIZES], *pn[MAX_SIZES];
    for (int i = 0; i < n; i++) {
        snprintf(vals[i], sizeof vals[i], "%dx%d", sz[i][0], sz[i][1]);
        snprintf(shown[i], sizeof shown[i], "%d × %d", sz[i][0], sz[i][1]);   // U+00D7, the multiplication sign
        pv[i] = vals[i];
        pn[i] = shown[i];
    }
    opt_choice_list("TOTK_WINDOW_SIZE", UI_MENU_WINDOW_SIZE, pv, pn, n, UI_MENU_WINDOW_SIZE_DESC);
}

// Frame generation switches while the game runs once Streamline is loaded (vk_slfg.cpp); else the note says what it takes.
static void row_framegen(void) {
    static const char *const framegen[] = {"0", "2"};
    const char *names[] = {menu_text(UI_MENU_OFF), "2x"};
    const char *note = slfg_active() ? nullptr
                       : menu_text(slfg_wanted_at_start() ? UI_MENU_FRAMEGEN_UNAVAILABLE : UI_MENU_AFTER_RESTART);
    opt_choice_list("TOTK_FRAMEGEN", UI_MENU_FRAMEGEN, framegen, names, 2, UI_MENU_FRAMEGEN_DESC, -1, note);
    opt_toggle("TOTK_FRAMEGEN_PRELOAD", UI_MENU_FG_PRELOAD, UI_MENU_FG_PRELOAD_DESC);
}

static void row_shadow_scale(void) {
    static const char *const vals[] = {"1", "2", "3", "4"};
    static const char *const names[] = {"960 (1x)", "1920 (2x)", "2880 (3x)", "3840 (4x)"};
    opt_choice_list("TOTK_SHADOW_SCALE", UI_MENU_SHADOW_SCALE, vals, names, 4, UI_MENU_SHADOW_SCALE_DESC);
}

// The size the game itself draws at (za_res.c); "" is the game's own 1920x1080. A size set in lumen.ini that is not
// listed shows as written.
static void row_za_res(void) {
    static const char *const vals[] = {"", "1280x720", "1600x900", "2560x1440", "3200x1800", "3840x2160"};
    const char *names[] = {menu_text(UI_MENU_ZA_RES_GAME), "1280 × 720", "1600 × 900", "2560 × 1440", "3200 × 1800",
                           "3840 × 2160"};   // U+00D7, as the window sizes
    opt_choice_list("TOTK_ZA_RES", UI_MENU_ZA_RES, vals, names, 6, UI_MENU_ZA_RES_DESC);
}

static void row_gpu(void) {
    const char *vals[MAX_GPUS + 1], *names[MAX_GPUS + 1];
    char idx[MAX_GPUS][4];
    vals[0] = "";
    names[0] = menu_text(UI_MENU_GPU_AUTO);
    for (int i = 0; i < g_gpu_n; i++) {
        snprintf(idx[i], sizeof idx[i], "%d", i);
        vals[i + 1] = idx[i];
        names[i + 1] = g_gpu_names[i];
    }
    opt_choice_list("TOTK_GPU_INDEX", UI_MENU_GPU, vals, names, g_gpu_n + 1, UI_MENU_GPU_DESC);
}

// The game language (ui_text_game_langs), each under its own name. A code that names no entry exactly (older "en",
// "en-GB", "fr-CA") selects the first entry of the same catalog language.
static void row_game_lang(void) {
    UiGameLang langs[16];
    int n = ui_text_game_langs(langs, 16);
    const char *vals[17], *names[17];
    vals[0] = "";
    names[0] = menu_text(UI_MENU_GAME_LANG_AUTO);
    const char *now = cfg_value("TOTK_LANG");
    int cur = *now ? -1 : 0;
    for (int i = 1; i <= n; i++) {
        vals[i] = langs[i - 1].code;
        names[i] = menu_text(langs[i - 1].name);
        if (*now && !strcmp(now, vals[i])) cur = i;
    }
    for (int i = 1; i <= n && *now && cur < 0; i++)
        if (!strcmp(ui_text_lang(now), ui_text_lang(vals[i]))) cur = i;
    opt_choice_list("TOTK_LANG", UI_MENU_GAME_LANG, vals, names, n + 1, UI_MENU_GAME_LANG_DESC, cur);
}

// The frame limit (frame_rate.c): Z-A runs at 30 or 60, and above 60 only with za_highfps (the switch of the
// Experimental group). Unset, the older fps60 = 0 still means 30.
static int fps_limit_is_30(void) {
    const char *set = cfg_get("TOTK_FPS_LIMIT"), *old = cfg_get("TOTK_FPS60");
    return set && *set ? strtol(set, NULL, 10) == 30 : old && !strcmp(old, "0");
}

static const char *const kFpsValues[] = {"30", "60", "90", "120", "144", "display"};
enum { FPS_60_COUNT = 2, FPS_COUNT = sizeof kFpsValues / sizeof *kFpsValues };

// The index of the set limit among the values above 60, FPS_COUNT for another rate above 60 (100 from lumen.ini), -1
// for none.
static int fps_limit_above_60(void) {
    const char *set = cfg_get("TOTK_FPS_LIMIT");
    if (!set) return -1;
    for (int i = FPS_60_COUNT; i < FPS_COUNT; i++)
        if (!strcmp(set, kFpsValues[i])) return i;
    char *end;
    return strtol(set, &end, 10) > 60 && !*end ? FPS_COUNT : -1;
}

static const char *fps_name(int i) {
    if (i < 0 || i >= FPS_COUNT) return cfg_value("TOTK_FPS_LIMIT");   // a rate the list does not hold
    static const UiTextId ids[FPS_COUNT] = {UI_MENU_FPS_30, UI_MENU_FPS_60, UI_MENU_FPS_90, UI_MENU_FPS_120,
                                            UI_MENU_FPS_144, UI_MENU_FPS_DISPLAY};
    return menu_text(ids[i]);
}

// The limit as the row shows it.
static int fps_limit_index(void) {
    int above = fps_limit_above_60();
    if (above >= 0 && cfg_bool("TOTK_ZA_HIGHFPS")) return above < FPS_COUNT ? above : -1;   // -1: shown as it is
    return fps_limit_is_30() ? 0 : 1;
}

// The note says why the game does not run at the chosen rate: the switch is off, or it needs a restart.
static void row_fps_limit() {
    const char *names[FPS_COUNT];
    for (int i = 0; i < FPS_COUNT; i++) names[i] = fps_name(i);
    bool high = cfg_bool("TOTK_ZA_HIGHFPS");
    int above = fps_limit_above_60();
    char note[160];
    const char *shown = nullptr;
    if (above >= 0 && !high) {
        snprintf(note, sizeof note, menu_text(UI_MENU_FPS_ABOVE_OFF), fps_name(above));
        shown = note;
    } else if (above >= 0 && !za_highfps_active()) {
        shown = menu_text(UI_MENU_FPS_ABOVE_RESTART);
    }
    opt_choice_list("TOTK_FPS_LIMIT", UI_MENU_FPS_LIMIT, kFpsValues, names, high ? FPS_COUNT : FPS_60_COUNT,
                    UI_MENU_FPS_LIMIT_DESC, fps_limit_index(), shown);
}

// Settings not yet proven in play, together.
static void rows_experimental(void) {
    opt_group(UI_MENU_GROUP_EXPERIMENTAL);
    if (opt_toggle("TOTK_ZA_HIGHFPS", UI_MENU_HIGHFPS, UI_MENU_HIGHFPS_DESC) && !cfg_bool("TOTK_ZA_HIGHFPS") &&
        fps_limit_above_60() >= 0) {   // switched off: the limit goes back to 60 with it
        cfg_set("TOTK_FPS_LIMIT", "60");
        cfg_save();
    }
    opt_toggle("TOTK_ZA_LADDER60", UI_MENU_LADDER60, UI_MENU_LADDER60_DESC);
    static const UiTextId scene[] = {UI_MENU_OFF, UI_MENU_SCENE_UPSCALER_FSR3};
    if (!cfg_bool("TOTK_DLAA") && !strcmp(cfg_value("TOTK_SCENE_UPSCALER"), "off")) opt_disable_next(UI_MENU_NEEDS_DLAA);
    opt_choice("TOTK_SCENE_UPSCALER", UI_MENU_SCENE_UPSCALER, scene, 2, UI_MENU_SCENE_UPSCALER_DESC);
    if (!strcmp(cfg_value("TOTK_DLSS"), "dlaa") && !cfg_bool("TOTK_DLSS_HDR_INPUT"))
        opt_disable_next(UI_MENU_DLSS_HDR_NEEDS);
    opt_toggle("TOTK_DLSS_HDR_INPUT", UI_MENU_DLSS_HDR, UI_MENU_DLSS_HDR_DESC);
}

static void row_npc_budget(void) {
    static const char *const vals[] = {"0", "32", "48", "64", "96", "128"};
    const char *names[] = {menu_text(UI_MENU_NPC_GAME), "32", "48", "64", "96", "128"};
    opt_choice_list("TOTK_NPC_BUDGET", UI_MENU_NPC_BUDGET, vals, names, 6, UI_MENU_NPC_BUDGET_DESC);
}

// The menu's name of a TOTK_VK_PRESENT mode (gfx_window_present_mode); NULL for another.
static const char *present_name(const char *mode) {
    static const struct { const char *mode; UiTextId name; } names[] = {
        {"mailbox", UI_MENU_PRESENT_MAILBOX}, {"fifo", UI_MENU_PRESENT_VSYNC}, {"immediate", UI_MENU_PRESENT_IMMEDIATE},
    };
    for (const auto &n : names)
        if (!strcmp(n.mode, mode)) return menu_text(n.name);
    return nullptr;
}

// "in use: VSync" under the Presentation value when the swapchain got another mode than the setting (a driver without
// mailbox gets fifo); NULL when they agree or before the first swapchain.
static const char *present_note(void) {
    const char *got = gfx_window_present_mode(), *name = present_name(got);
    if (!*got || !strcmp(got, cfg_value("TOTK_VK_PRESENT")) || !name) return nullptr;
    static char note[96];
    snprintf(note, sizeof note, menu_text(UI_MENU_PRESENT_IN_USE), name);
    return note;
}

// ---- the tabs
// Colour adjustment (vk_color.c): a profile writes the four values (STS78721's presets, issue #136); moving one of them
// makes the profile Custom.
static void rows_color(void) {
    static const struct { const char *name, *b, *c, *s, *g; } presets[] = {
        {"default", "0", "100", "100", "1"}, {"vivid", "0", "115", "135", "0.95"}, {"clarity", "2", "110", "115", "1"}};
    static const UiTextId names[] = {UI_MENU_COLOR_DEFAULT, UI_MENU_COLOR_VIVID, UI_MENU_COLOR_CLARITY,
                                     UI_MENU_COLOR_CUSTOM};
    opt_group(UI_MENU_COLOR);
    if (opt_choice("TOTK_COLOR_PRESET", UI_MENU_COLOR_PRESET, names, 4, UI_MENU_COLOR_PRESET_DESC)) {
        const char *p = cfg_value("TOTK_COLOR_PRESET");
        for (const auto &e : presets)
            if (!strcmp(p, e.name)) {
                cfg_set("TOTK_COLOR_BRIGHTNESS", e.b), cfg_set("TOTK_COLOR_CONTRAST", e.c);
                cfg_set("TOTK_COLOR_SATURATION", e.s), cfg_set("TOTK_COLOR_GAMMA", e.g);
                cfg_save();
            }
    }
    bool moved = opt_slider("TOTK_COLOR_BRIGHTNESS", UI_MENU_COLOR_BRIGHTNESS, -30, 30, UI_MENU_COLOR_BRIGHTNESS_DESC, 1,
                            "%+.0f %%");
    moved |= opt_slider("TOTK_COLOR_CONTRAST", UI_MENU_COLOR_CONTRAST, 70, 150, UI_MENU_COLOR_CONTRAST_DESC, 5, "%.0f %%");
    moved |= opt_slider("TOTK_COLOR_SATURATION", UI_MENU_COLOR_SATURATION, 50, 200, UI_MENU_COLOR_SATURATION_DESC, 5,
                        "%.0f %%");
    moved |= opt_slider("TOTK_COLOR_GAMMA", UI_MENU_COLOR_GAMMA, 0.8f, 1.2f, UI_MENU_COLOR_GAMMA_DESC, 0.02f, "%.2f");
    if (moved && strcmp(cfg_value("TOTK_COLOR_PRESET"), "custom")) {
        cfg_set("TOTK_COLOR_PRESET", "custom");
        cfg_save();
    }
}

static void rows_screen(void) {
    opt_toggle("TOTK_FULLSCREEN", UI_MENU_FULLSCREEN, UI_MENU_FULLSCREEN_DESC);
    row_window_size();
    static const UiTextId present[] = {UI_MENU_PRESENT_MAILBOX, UI_MENU_PRESENT_VSYNC, UI_MENU_PRESENT_IMMEDIATE};
    opt_choice("TOTK_VK_PRESENT", UI_MENU_PRESENT, present, 3, UI_MENU_PRESENT_DESC, present_note());
    row_gpu();
    static const UiTextId perf[] = {UI_MENU_PERF_OFF, UI_MENU_PERF_FPS, UI_MENU_PERF_FULL};
    opt_choice("TOTK_PERF_OVERLAY", UI_MENU_PERF_OVERLAY, perf, 3, UI_MENU_PERF_OVERLAY_DESC);
    opt_group(UI_MENU_GRAPHICS);
    row_za_res();
    static const UiTextId up[] = {UI_MENU_UPSCALER_FSR, UI_MENU_UPSCALER_BILINEAR};
    opt_choice("TOTK_UPSCALER", UI_MENU_UPSCALER, up, 2, UI_MENU_UPSCALER_DESC);
    opt_slider("TOTK_SHARPNESS", UI_MENU_SHARPNESS, 0, 100, UI_MENU_SHARPNESS_DESC, 5, "%.0f %%");
    static const UiTextId aspect[] = {UI_MENU_ASPECT_FIT, UI_MENU_ASPECT_STRETCH};
    opt_choice("TOTK_ASPECT", UI_MENU_ASPECT, aspect, 2, UI_MENU_ASPECT_DESC);
    static const UiTextId movie_aspect[] = {UI_MENU_MOVIE_ASPECT_KEEP, UI_MENU_MOVIE_ASPECT_STRETCH};
    opt_choice("TOTK_MOVIE_ASPECT", UI_MENU_MOVIE_ASPECT, movie_aspect, 2, UI_MENU_MOVIE_ASPECT_DESC);
    opt_toggle("TOTK_ULTRAWIDE", UI_MENU_ULTRAWIDE, UI_MENU_ULTRAWIDE_DESC);
    static const char *const aniso[] = {"game", "2", "4", "8", "16"};
    const char *aniso_names[] = {menu_text(UI_MENU_ANISO_GAME), "2x", "4x", "8x", "16x"};
    opt_choice_list("TOTK_ANISO", UI_MENU_ANISO, aniso, aniso_names, 5, UI_MENU_ANISO_DESC);
    static const char *const dist[] = {"1", "2", "3", "4"};
    const char *dist_names[] = {"1x", "2x", "3x", "4x"};
    opt_choice_list("TOTK_PROP_DISTANCE", UI_MENU_PROP_DIST, dist, dist_names, 4, UI_MENU_PROP_DIST_DESC);
    row_shadow_scale();
    opt_slider("TOTK_PCSS", UI_MENU_PCSS, 0, 200, UI_MENU_PCSS_DESC, 10, "%.0f %%");
    opt_toggle("TOTK_DLAA", UI_MENU_DLAA, UI_MENU_DLAA_DESC);
    static const UiTextId dlss[] = {UI_MENU_DLSS_DLAA, UI_MENU_DLSS_QUALITY, UI_MENU_DLSS_BALANCED,
                                    UI_MENU_DLSS_PERFORMANCE, UI_MENU_DLSS_ULTRA};
    opt_choice("TOTK_DLSS", UI_MENU_DLSS, dlss, 5, UI_MENU_DLSS_DESC);
    static const UiTextId preset[] = {UI_MENU_DLSS_PRESET_DEFAULT, UI_MENU_DLSS_PRESET_K, UI_MENU_DLSS_PRESET_J};
    opt_choice("TOTK_DLSS_PRESET", UI_MENU_DLSS_PRESET, preset, 3, UI_MENU_DLSS_PRESET_DESC);
    static const UiTextId chars[] = {UI_MENU_DLSS_CHARS_OFF, UI_MENU_DLSS_CHARS_LIGHT, UI_MENU_DLSS_CHARS_MEDIUM,
                                     UI_MENU_DLSS_CHARS_FULL};
    opt_choice("TOTK_DLSS_CHAR_MASK", UI_MENU_DLSS_CHARS, chars, 4, UI_MENU_DLSS_CHARS_DESC);
    if (!cfg_bool("TOTK_DLAA") && !cfg_bool("TOTK_NGX_BG")) opt_disable_next(UI_MENU_NGX_BG_NEEDS);
    opt_toggle("TOTK_NGX_BG", UI_MENU_NGX_BG, UI_MENU_NGX_BG_DESC);
    row_framegen();
    opt_toggle("TOTK_FXAA", UI_MENU_FXAA, UI_MENU_FXAA_DESC);
    rows_color();
    opt_group(UI_MENU_HDR_GROUP);
    opt_toggle("TOTK_HDR", UI_MENU_HDR, UI_MENU_HDR_DESC);
    opt_slider("TOTK_HDR_PEAK_NITS", UI_MENU_HDR_PEAK, 400, 10000, UI_MENU_HDR_PEAK_DESC, 50, "%.0f");
    opt_slider("TOTK_HDR_GAME_NITS", UI_MENU_HDR_GAME, 80, 500, UI_MENU_HDR_GAME_DESC, 5, "%.0f");
    opt_slider("TOTK_HDR_UI_NITS", UI_MENU_HDR_UI, 80, 500, UI_MENU_HDR_UI_DESC, 5, "%.0f");
    opt_slider("TOTK_HDR_HUE", UI_MENU_HDR_HUE, 0, 100, UI_MENU_HDR_HUE_DESC, 5, "%.0f %%");
}

// Play time across runs (playtime.c), read only. Hidden while it is not counted (no profile directory).
static void row_play_time(void) {
    uint64_t total, session;
    if (!playtime_get(&total, &session)) return;
    char value[64], run[64], note[96];
    snprintf(value, sizeof value, menu_text(UI_MENU_PLAY_TIME_HM), (unsigned long long)(total / 3600),
             (unsigned)(total / 60 % 60));
    snprintf(run, sizeof run, menu_text(UI_MENU_PLAY_TIME_HM), (unsigned long long)(session / 3600),
             (unsigned)(session / 60 % 60));
    snprintf(note, sizeof note, menu_text(UI_MENU_PLAY_TIME_SESSION), run);
    opt_search_ids(UI_MENU_PLAY_TIME, UI_MENU_PLAY_TIME_DESC);
    opt_text_row("##play_time", menu_text(UI_MENU_PLAY_TIME), value, note, menu_text(UI_MENU_PLAY_TIME_DESC), false);
}

static void rows_game(void) {
    row_fps_limit();
    opt_toggle("TOTK_FRAME_QUEUE", UI_MENU_FRAME_QUEUE, UI_MENU_FRAME_QUEUE_DESC);
    row_game_lang();
    static const UiTextId mode[] = {UI_MENU_MODE_DOCKED, UI_MENU_MODE_HANDHELD};
    opt_choice("TOTK_OPERATION_MODE", UI_MENU_OPERATION_MODE, mode, 2, UI_MENU_OPERATION_MODE_DESC);
    opt_toggle("TOTK_ASSUME_FOCUS", UI_MENU_ASSUME_FOCUS, UI_MENU_ASSUME_FOCUS_DESC);
    row_npc_budget();
    opt_toggle("TOTK_MYSTERY_GIFT", UI_MENU_MYSTERY_GIFT, UI_MENU_MYSTERY_GIFT_DESC);
    row_play_time();
    rows_experimental();
}

static void rows_sound(void) {
    opt_slider("TOTK_VOLUME", UI_MENU_VOLUME, 0, 100, UI_MENU_VOLUME_DESC, 5, "%.0f %%");
    static const UiTextId channels[] = {UI_MENU_CHANNELS_AUTO, UI_MENU_CHANNELS_STEREO, UI_MENU_CHANNELS_51};
    opt_choice("TOTK_AUDIO_CHANNELS", UI_MENU_AUDIO_CHANNELS, channels, 3, UI_MENU_AUDIO_CHANNELS_DESC);
}

// A confirmation is open (Controls: restart, Advanced: reset): B and Esc close it, not the menu; L / R stay on the page.
static bool g_modal;

// The note under the layout: Automatic with a gamepad connected, the layout it picked ("in use: Xbox"); Z-A's move
// diamonds are read at start (romfs.c overlay_init) while the layout changes live, so "after restart" while the loaded
// diamonds are not the ones the layout asks for. NULL when there is neither.
static const char *pad_layout_note(void) {
    int places = romfs_places();
    bool later = places >= 0 && input_places_wanted(cfg_value("TOTK_PAD_LAYOUT"), input_prompts_resolve(PROMPTS_AUTO)) != places;
    int got = input_pad_layout();
    if (got < 0 || strcmp(cfg_value("TOTK_PAD_LAYOUT"), "auto")) return later ? menu_text(UI_MENU_AFTER_RESTART) : nullptr;
    static char note[160];
    int n = snprintf(note, sizeof note, menu_text(UI_MENU_PAD_LAYOUT_IN_USE),
                     menu_text(got == PAD_LAYOUT_XBOX ? UI_MENU_PAD_LAYOUT_XBOX : UI_MENU_PAD_LAYOUT_NINTENDO));
    if (later && n > 0 && n < (int)sizeof note)
        snprintf(note + n, sizeof note - n, ", %s", menu_text(UI_MENU_AFTER_RESTART));
    return note;
}

// The action a key presses, or -1: the walk key is a key of its own, but Shift is B in the default bindings, and a
// walk key that also presses something walks and does that something at the same time. The bindings come from a
// snapshot, and every key of an action is looked at: binds_refresh rebuilds the live table on the polling thread while
// the menu draws, and an action may hold more than the two keys its cells show.
static int key_action(const InputMap *m, int key) {
    for (int a = 0; a < ACTION_COUNT; a++) {
        uint8_t keys[INPUT_BINDING_MAX];
        int n = input_map_keys_of(m, a, keys, INPUT_BINDING_MAX);
        for (int i = 0; i < n; i++)
            if (keys[i] == key) return a;
    }
    return -1;
}

// The walk key as the handful of keys a player is likely to pick. "none" rather than an empty value closes it: an
// unset key falls back to the default in the settings table, the same as a fresh installation. lumen.ini takes any name
// input_map.c knows (walks of the keyboard sticks, not of the gamepad). A key the current bindings also use says which
// action it presses.
static void row_walk_key(void) {
    static const char *const keys[] = {"none", "lshift", "lalt", "lctrl", "tab", "capslock"};
    const char *names[sizeof keys / sizeof *keys] = {menu_text(UI_MENU_OFF), "Shift", "Alt", "Ctrl", "Tab", "Caps Lock"};
    const char *cur = cfg_value("TOTK_WALK_KEY");
    static char note[64];
    const char *n = nullptr;
    InputMap m;
    input_map_snapshot(&m);
    for (int k = KEY_A; k < KEY_COUNT && !n; k++) {
        if (!input_key_name(k) || strcasecmp(input_key_name(k), cur)) continue;
        int a = key_action(&m, k);
        if (a >= 0 && input_action_name(a)) snprintf(note, sizeof note, menu_text(UI_MENU_WALK_KEY_TAKEN), input_action_name(a)), n = note;
    }
    opt_choice_list("TOTK_WALK_KEY", UI_MENU_WALK_KEY, keys, names, sizeof keys / sizeof *keys, UI_MENU_WALK_KEY_DESC,
                    -1, n);
}

// The note under the prompts. The settings name a folder of prompts (input_prompts_folder: the prompts and the pad
// layout, as a layout that puts A on the right button needs the face buttons named the other way round), but the game
// reads its fonts and UI archive once at start (romfs.c overlay_init). While the folder in use differs: "files
// missing" when the setup did not write the one asked for, why it was left out at start (damaged, a game resolution
// that is not 16:9, a RomFS mod with the same files, TOTK_ROMFS_PATCHES), else "prompts change after restart", and only then
// *restart is set: a restart would bring the prompts asked for. NULL when they match.
static const char *prompts_note(bool *restart) {
    *restart = false;
    const char *layout = cfg_value("TOTK_PAD_LAYOUT"), *used = romfs_prompts();
    // Z-A: the keyboard, PlayStation and Xbox prompts are images swapped at texture upload (ui_icons.c), not RomFS
    // files; every table is read at start and the style follows the settings (and with auto the pad) without a restart.
    {
        if (input_prompts_pick(cfg_get("TOTK_PROMPTS"), layout) == PROMPTS_AUTO)
            return ui_icons_failed() && !ui_icons_active() ? menu_text(UI_MENU_PROMPTS_FAILED) : nullptr;
        const char *icon_style = ui_icons_style_for(cfg_get("TOTK_PROMPTS"), layout), *active = ui_icons_active();
        // Prompt images exist for this style: the port's own (Z-A); else the RomFS folders below (TotK) answer.
        // PlayStation has none of those, and Xbox only where the setup wrote its folder (TotK).
        bool images_only = icon_style && (!strncmp(icon_style, "ps", 2) ||
                                          (!strncmp(icon_style, "xbox", 4) &&
                                           !romfs_prompts_ready(input_prompts_folder(PROMPTS_XBOX, layout))));
        if (icon_style && (ui_icons_ready(icon_style) || images_only)) {
            if (!ui_icons_ready(icon_style)) return menu_text(UI_MENU_PROMPTS_MISSING);
            if (ui_icons_failed() && !active) return menu_text(UI_MENU_PROMPTS_FAILED);
            if (!active || strcmp(active, icon_style)) return *restart = true, menu_text(UI_MENU_PROMPTS_RESTART);
            return nullptr;
        }
        if (active) return *restart = true, menu_text(UI_MENU_PROMPTS_RESTART);
    }
    const char *want = input_prompts_folder(input_prompts_resolve(input_prompts_pick(cfg_get("TOTK_PROMPTS"), layout)), layout);
    if (want == used || (want && used && !strcmp(want, used))) return nullptr;
    // A game resolution of another shape needs a folder of its own for the PC prompts (romfs-patches-pc-<w>x<h>), which
    // the setup does not write: the shape is the reason then, not the setup.
    int off = romfs_prompts_off(want);
    if (want && !romfs_prompts_ready(want) && off != ROMFS_PROMPTS_SHAPE) return menu_text(UI_MENU_PROMPTS_MISSING);
    switch (off) {
    case ROMFS_PROMPTS_FAILED: return menu_text(UI_MENU_PROMPTS_FAILED);
    case ROMFS_PROMPTS_SHAPE: return menu_text(UI_MENU_PROMPTS_OFF_SHAPE);
    case ROMFS_PROMPTS_MODS: return menu_text(UI_MENU_PROMPTS_OFF_MODS);
    case ROMFS_PROMPTS_PATCHES: return menu_text(UI_MENU_PROMPTS_OFF_PATCHES);
    default: *restart = true; return menu_text(UI_MENU_PROMPTS_RESTART);
    }
}

// The confirmation of "Restart now", over the menu; Cancel has the cursor first. Restart writes lumen.ini, then closes
// the game as Quit does and starts it again (gfx_window_request_restart). It waits while the game writes a save, and
// the game stays when lumen.ini cannot be written, as the new prompts would not come back. From the rebuild row
// (restart_rebuild) Restart also lets the next start rebuild for files whose last rebuild failed (rebuild_allow).
static bool restart_rebuild;
static void restart_confirm(void) {
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("##restart_confirm", nullptr,
                                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize))
        return;
    g_modal = true;
    ImGui::TextUnformatted(menu_text(UI_MENU_RESTART_CONFIRM));
    bool saving = fs_save_busy() != 0;
    if (saving || !cfg_last_save_ok())
        ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1), "%s",
                           menu_text(saving ? UI_MENU_RESTART_SAVING : UI_MENU_SAVE_FAILED));
    ImGui::Spacing();
    const char *yes = menu_text(UI_MENU_RESTART_YES), *no = menu_text(UI_MENU_RESET_NO);
    const ImGuiStyle &st = ImGui::GetStyle();
    float bw = fmaxf(ImGui::CalcTextSize(yes).x, ImGui::CalcTextSize(no).x) + st.FramePadding.x * 4;
    bool close = ImGui::Button(no, ImVec2(bw, 0));
    if (ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    ImGui::BeginDisabled(saving);
    if (ImGui::Button(yes, ImVec2(bw, 0)) && cfg_save()) {
        if (restart_rebuild) rebuild_allow();
        gfx_window_request_restart();
    }
    ImGui::EndDisabled();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
        close = true;
    if (close) {
        ImGui::CloseCurrentPopup();
        restart_rebuild = false;
        opt_focus_key("##restart");   // back on the row it came from
    }
    ImGui::EndPopup();
}

static bool g_ask_restart;   // a row asked for the restart confirmation; after_controls / after_mods open it

static void rows_controls(void) {
    static const UiTextId layout[] = {UI_MENU_PAD_LAYOUT_AUTO, UI_MENU_PAD_LAYOUT_NINTENDO, UI_MENU_PAD_LAYOUT_XBOX};
    opt_choice("TOTK_PAD_LAYOUT", UI_MENU_PAD_LAYOUT, layout, 3,
               romfs_places() >= 0 ? UI_MENU_PAD_LAYOUT_DESC_DIAMOND : UI_MENU_PAD_LAYOUT_DESC, pad_layout_note());
    static const UiTextId prompts[] = {UI_MENU_PROMPTS_NINTENDO, UI_MENU_PROMPTS_XBOX, UI_MENU_PROMPTS_PC,
                                       UI_MENU_PROMPTS_PS, UI_MENU_PROMPTS_AUTO};
    bool restart;
    const char *note = prompts_note(&restart);
    opt_choice("TOTK_PROMPTS", UI_MENU_PROMPTS, prompts, 5, UI_MENU_PROMPTS_DESC, note);
    if (restart && opt_button("##restart", UI_MENU_RESTART, UI_MENU_RESTART_DESC)) g_ask_restart = true;
#ifdef _WIN32
    opt_toggle("TOTK_PAD_BACKGROUND", UI_MENU_PAD_BACKGROUND, UI_MENU_PAD_BACKGROUND_DESC);
#endif
    opt_toggle("TOTK_MOTION", UI_MENU_MOTION, UI_MENU_MOTION_DESC);
    opt_slider("TOTK_RUMBLE_STRENGTH", UI_MENU_RUMBLE_STRENGTH, 0, 300, UI_MENU_RUMBLE_STRENGTH_DESC, 10, "%.0f %%");
    opt_slider("TOTK_RUMBLE_CURVE", UI_MENU_RUMBLE_CURVE, 0.2f, 1.5f, UI_MENU_RUMBLE_CURVE_DESC, 0.05f, "%.2f");
    opt_toggle("TOTK_RUMBLE_TRIGGERS", UI_MENU_RUMBLE_TRIGGERS, UI_MENU_RUMBLE_TRIGGERS_DESC);
    opt_slider("TOTK_MOUSE_SENS", UI_MENU_MOUSE_SENS, 0, 10, UI_MENU_MOUSE_SENS_DESC, 0.1f, "%.1f");
    row_walk_key();
    opt_slider("TOTK_WALK_SCALE", UI_MENU_WALK_SCALE, 0.2f, 0.9f, UI_MENU_WALK_SCALE_DESC, 0.01f, "%.2f");
    // Analog sticks: one dead zone row per stick, falling back to TOTK_STICK_DEADZONE (both sticks) while unset. With
    // a gamepad connected each row shows its stick's deflection now, before the dead zone: a drifting stick's resting
    // value, to set it above.
    opt_group(UI_MENU_GROUP_STICKS);
    double now[2];
    bool pad = input_pad_stick_percent(now) != 0;
    char stick_note[2][64];
    for (int s = 0; s < 2; s++)
        snprintf(stick_note[s], sizeof stick_note[s], menu_text(UI_MENU_STICK_DEADZONE_NOW), now[s]);
    opt_slider("TOTK_LSTICK_DEADZONE", UI_MENU_LSTICK_DEADZONE, 0, 50, UI_MENU_STICK_DEADZONE_DESC, 1, "%.0f %%",
               pad ? stick_note[0] : nullptr, "TOTK_STICK_DEADZONE");
    opt_slider("TOTK_RSTICK_DEADZONE", UI_MENU_RSTICK_DEADZONE, 0, 50, UI_MENU_STICK_DEADZONE_DESC, 1, "%.0f %%",
               pad ? stick_note[1] : nullptr, "TOTK_STICK_DEADZONE");
    binds_rows(g_style_scale);
}

// After the page, at the level BeginPopupModal looks a popup up: the remapping capture and the restart confirmation
// (the Controls and Mods rows share it).
static void after_restart_rows(void) {
    if (g_ask_restart) ImGui::OpenPopup("##restart_confirm");
    g_ask_restart = false;
    restart_confirm();
}

static void rows_menu(void) {
    static const UiTextId langs[] = {UI_MENU_MENU_LANG_AUTO, UI_MENU_LANGNAME_EN, UI_MENU_LANGNAME_RU,
                                     UI_MENU_LANGNAME_PT_BR, UI_MENU_LANGNAME_ZH_HANS};
    opt_choice("TOTK_MENU_LANG", UI_MENU_MENU_LANG, langs, sizeof langs / sizeof *langs, UI_MENU_MENU_LANG_DESC);
    opt_toggle("TOTK_DISCORD_RPC", UI_MENU_DISCORD_RPC, UI_MENU_DISCORD_RPC_DESC);
}

// ---- Advanced: the testing and troubleshooting keys, the bug report helpers and the reset of every setting

// A thread count with no fixed default: Automatic (unset), then the common counts.
static void row_threads(const char *key, UiTextId label, UiTextId desc) {
    static const char *const vals[] = {"", "1", "2", "4", "6", "8", "12", "16", "24", "32", "48", "64"};
    enum { N = sizeof vals / sizeof *vals };
    const char *names[N];
    names[0] = menu_text(UI_MENU_AUTO);
    for (int i = 1; i < N; i++) names[i] = vals[i];
    opt_choice_list(key, label, vals, names, N, desc);
}

// A free-text key shown as Off (unset) / On (value set): On writes on_value, any set value reads as On.
static void row_set_or_not(const char *key, UiTextId label, UiTextId desc, const char *on_value) {
    const char *vals[] = {"", on_value}, *names[] = {menu_text(UI_MENU_OFF), menu_text(UI_MENU_ON)};
    opt_choice_list(key, label, vals, names, 2, desc, *cfg_value(key) ? 1 : 0);
}

static bool validation_layer_present(void) {
    static int have = -1;
    if (have < 0) {
        uint32_t n = 0;
        vkEnumerateInstanceLayerProperties(&n, nullptr);
        VkLayerProperties *l = (VkLayerProperties *)calloc(n ? n : 1, sizeof *l);
        if (l && vkEnumerateInstanceLayerProperties(&n, l) >= 0)
            for (uint32_t i = 0; i < n && have <= 0; i++) have = !strcmp(l[i].layerName, "VK_LAYER_KHRONOS_validation");
        free(l);
        if (have < 0) have = 0;
    }
    return have != 0;
}

// Every setting the menu shows back to its default (the environment's keys stay), written to lumen.ini.
static void reset_all(void) {
    const char *keys[256];
    int n = 0;
    for (const CfgMeta *m; n < 256 && (m = cfg_meta_at(n)); n++) keys[n] = m->key;
    int done = cfg_reset(keys, n);
    opt_save_soon();
    rt_log("menu: reset %d settings to their defaults", done);
}

// A button's result shown in its value for a few seconds: 1 done (done_text), -1 failed.
struct ActionNote { uint64_t until; int result; };

static const char *action_value(const ActionNote &a, UiTextId done_text) {
    if (!a.result || plat_now_ns() > a.until) return "";
    return menu_text(a.result > 0 ? done_text : UI_MENU_ACTION_FAILED);
}

static void action_done(ActionNote &a, bool ok) { a = {plat_now_ns() + 3000000000ull, ok ? 1 : -1}; }

static bool g_ask_reset;

static void rows_advanced(void) {
    static ActionNote copy_note, log_note;
    opt_text(UI_MENU_ADV_WARNING, true);

    opt_group(UI_MENU_GROUP_SCHED);
    static const UiTextId preempt[] = {UI_MENU_PREEMPT_OFF, UI_MENU_PREEMPT_ON, UI_MENU_PREEMPT_INHERIT};   // 0|1|2
    opt_choice("TOTK_ASYNC_PREEMPT", UI_MENU_ASYNC_PREEMPT, preempt, 3, UI_MENU_ASYNC_PREEMPT_DESC);
    opt_toggle("TOTK_REPLAY_ASYNC", UI_MENU_REPLAY_ASYNC, UI_MENU_REPLAY_ASYNC_DESC);
    opt_toggle("TOTK_TIMER_1MS", UI_MENU_TIMER_1MS, UI_MENU_TIMER_1MS_DESC);

    opt_group(UI_MENU_GROUP_SHADERS);
    static const UiTextId wait[] = {UI_MENU_PIPE_WAIT_DEFAULT, UI_MENU_PIPE_WAIT_DRAW};
    opt_choice("TOTK_PIPE_WAIT", UI_MENU_PIPE_WAIT, wait, 2, UI_MENU_PIPE_WAIT_DESC);
    static const UiTextId skip[] = {UI_MENU_PIPE_SKIP_STRICT, UI_MENU_PIPE_SKIP_ANY, UI_MENU_PIPE_SKIP_FULLSCREEN};
    opt_choice("TOTK_PIPE_SKIP", UI_MENU_PIPE_SKIP, skip, 3, UI_MENU_PIPE_SKIP_DESC);
    opt_toggle("TOTK_LIB_PREBUILD", UI_MENU_LIB_PREBUILD, UI_MENU_LIB_PREBUILD_DESC);
    row_threads("TOTK_LIB_PREBUILD_THREADS", UI_MENU_LIB_PREBUILD_THREADS, UI_MENU_LIB_PREBUILD_THREADS_DESC);
    opt_toggle("TOTK_PIPE_PREBUILD", UI_MENU_PIPE_PREBUILD, UI_MENU_PIPE_PREBUILD_DESC);
    row_threads("TOTK_PREWARM_XLATE", UI_MENU_PREWARM_XLATE, UI_MENU_PREWARM_XLATE_DESC);
    opt_toggle("TOTK_GPL", UI_MENU_GPL, UI_MENU_GPL_DESC);

    opt_group(UI_MENU_GROUP_TEXMEM);
    static const UiTextId astc[] = {UI_MENU_ASTC_AUTO, UI_MENU_ASTC_GPU, UI_MENU_ASTC_NATIVE, UI_MENU_ASTC_CPU};
    opt_choice("TOTK_ASTC", UI_MENU_ASTC, astc, 4, UI_MENU_ASTC_DESC);
    static const UiTextId mem[] = {UI_MENU_MEMORY_AUTO, UI_MENU_MEMORY_IMPORT, UI_MENU_MEMORY_MIRROR,
                                   UI_MENU_MEMORY_VERIFY};
    opt_choice("TOTK_MEMORY", UI_MENU_MEMORY, mem, 4, UI_MENU_MEMORY_DESC);
    opt_toggle("TOTK_TEX_ALIAS", UI_MENU_TEX_ALIAS, UI_MENU_TEX_ALIAS_DESC);
    opt_slider("TOTK_TEX_VRAM_PRESSURE", UI_MENU_TEX_VRAM_PRESSURE, 0, 100, UI_MENU_TEX_VRAM_PRESSURE_DESC, 1, "%.0f%%");
    static const UiTextId astc_bc[] = {UI_MENU_AUTO, UI_MENU_OFF, UI_MENU_ON};   // unset, 0, 1
    opt_choice("TOTK_ASTC_BC", UI_MENU_ASTC_BC, astc_bc, 3, UI_MENU_ASTC_BC_DESC);

    opt_group(UI_MENU_GROUP_FIXES);
    opt_toggle("TOTK_LOD_GUARD", UI_MENU_LOD_GUARD, UI_MENU_LOD_GUARD_DESC);
    opt_toggle("TOTK_FIX_C0", UI_MENU_FIX_C0, UI_MENU_FIX_C0_DESC);
    opt_toggle("TOTK_FIX_ZERO", UI_MENU_FIX_ZERO, UI_MENU_FIX_ZERO_DESC);
    opt_toggle("TOTK_BIND_SKIP", UI_MENU_BIND_SKIP, UI_MENU_BIND_SKIP_DESC);
    opt_toggle("TOTK_SHADER_MEMO", UI_MENU_SHADER_MEMO, UI_MENU_SHADER_MEMO_DESC);
    opt_toggle("TOTK_PIPE_MEMO", UI_MENU_PIPE_MEMO, UI_MENU_PIPE_MEMO_DESC);
    opt_toggle("TOTK_TEX_MEMO", UI_MENU_TEX_MEMO, UI_MENU_TEX_MEMO_DESC);
    opt_toggle("TOTK_DESC_TEMPLATE", UI_MENU_DESC_TEMPLATE, UI_MENU_DESC_TEMPLATE_DESC);
    opt_toggle("TOTK_PUSH_SKIP", UI_MENU_PUSH_SKIP, UI_MENU_PUSH_SKIP_DESC);
    opt_slider("TOTK_SPLIT_DRAWS", UI_MENU_SPLIT_DRAWS, 0, 1000, UI_MENU_SPLIT_DRAWS_DESC, 8, "%.0f");

    opt_group(UI_MENU_GROUP_VULKAN);
    if (!validation_layer_present() && !cfg_bool("TOTK_VK_VALIDATION")) opt_disable_next(UI_MENU_VK_VALIDATION_MISSING);
    opt_toggle("TOTK_VK_VALIDATION", UI_MENU_VK_VALIDATION, UI_MENU_VK_VALIDATION_DESC);
    static const UiTextId dyn[] = {UI_MENU_AUTO, UI_MENU_OFF, UI_MENU_ON};   // unset, 0, 1
    opt_choice("TOTK_VK_DYN_VERTEX", UI_MENU_VK_DYN_VERTEX, dyn, 3, UI_MENU_VK_DYN_VERTEX_DESC);
    opt_choice("TOTK_VK_DYN_A2C", UI_MENU_VK_DYN_A2C, dyn, 3, UI_MENU_VK_DYN_A2C_DESC);
    opt_toggle("TOTK_VK_SUBGROUP_PIN", UI_MENU_VK_SUBGROUP_PIN, UI_MENU_VK_SUBGROUP_PIN_DESC);

    opt_group(UI_MENU_GROUP_DIAG);
    row_set_or_not("TOTK_TRACE", UI_MENU_TRACE, UI_MENU_TRACE_DESC, "perf");
    opt_toggle("TOTK_FLIGHT", UI_MENU_FLIGHT, UI_MENU_FLIGHT_DESC);
    opt_slider("TOTK_FLIGHT_SPIKE_MS", UI_MENU_FLIGHT_SPIKE_MS, 0, 1000, UI_MENU_FLIGHT_SPIKE_MS_DESC, 10, "%.0f");
    opt_choice("TOTK_PASS_CRUMBS", UI_MENU_PASS_CRUMBS, dyn, 3, UI_MENU_PASS_CRUMBS_DESC);   // vk_crumbs.c pass marks
    static char rec_path[600];   // the recording goes beside the log
    if (!rec_path[0]) {
        char dir[512];
        snprintf(rec_path, sizeof rec_path, "%s/input-record.txt", sysinfo_log_folder(dir, sizeof dir) ? dir : ".");
    }
    row_set_or_not("TOTK_INPUT_RECORD", UI_MENU_INPUT_RECORD, UI_MENU_INPUT_RECORD_DESC, rec_path);
    if (opt_button("##open_log", UI_MENU_OPEN_LOG, UI_MENU_OPEN_LOG_DESC, action_value(log_note, UI_MENU_OPEN_LOG))) {
        char dir[512];
        bool ok = sysinfo_log_folder(dir, sizeof dir) && plat_open_folder(dir);
        if (!ok) action_done(log_note, false);   // success shows as the opened folder
    }
    if (opt_button("##copy_info", UI_MENU_COPY_INFO, UI_MENU_COPY_INFO_DESC,
                   action_value(copy_note, UI_MENU_COPY_INFO_DONE))) {
        static char text[16384];
        action_done(copy_note, sysinfo_text(text, sizeof text) > 0 && plat_clipboard_set(text));
    }
    if (opt_button("##reset", UI_MENU_RESET, UI_MENU_RESET_DESC)) g_ask_reset = true;
}

static void after_advanced(void) {
    if (g_ask_reset) ImGui::OpenPopup("##reset_confirm");   // at the level BeginPopupModal looks it up
    g_ask_reset = false;
    // the confirmation, over the menu; Cancel has the cursor first
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("##reset_confirm", nullptr,
                               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize)) {
        g_modal = true;
        ImGui::TextUnformatted(menu_text(UI_MENU_RESET_CONFIRM));
        ImGui::Spacing();
        const char *yes = menu_text(UI_MENU_RESET_YES), *no = menu_text(UI_MENU_RESET_NO);
        const ImGuiStyle &st = ImGui::GetStyle();
        float bw = fmaxf(ImGui::CalcTextSize(yes).x, ImGui::CalcTextSize(no).x) + st.FramePadding.x * 4;
        bool close = false;
        if (ImGui::Button(no, ImVec2(bw, 0))) close = true;
        if (ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button(yes, ImVec2(bw, 0))) {
            reset_all();
            close = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
            close = true;
        if (close) {
            ImGui::CloseCurrentPopup();
            opt_focus_key("##reset");   // back on the row it came from
        }
        ImGui::EndPopup();
    }
}

static const UiTextId kTabNames[TAB_COUNT] = {UI_MENU_TAB_SCREEN,   UI_MENU_TAB_GAME,   UI_MENU_TAB_SOUND,
                                              UI_MENU_TAB_CONTROLS, UI_MENU_TAB_MENU,
                                              UI_MENU_TAB_ADVANCED, UI_MENU_TAB_MODS};
static int g_tab;               // the tab shown
static int g_tab_request = -1;  // select this tab at the next layout; -1 none
static int g_focus_page = -1;   // this tab's first row takes the cursor once it is shown; -1 none

// A row of another tab: that tab opens with the row under the cursor.
static void go_to(int tab, const char *key) {
    g_tab_request = tab;
    opt_focus_key(key);
}

// ---- Mods: the mods folder (mods.c) with switches and the load order, then the port's own patches. The folder was
// read at start; the rows change the order and switches for the next start.
static void mods_builtin_rows(void) {
    opt_group(UI_MENU_MODS_BUILTIN);
    char fps[64];
    snprintf(fps, sizeof fps, "%s", fps_name(fps_limit_index()));
    if (opt_button("##mods_fps60", UI_MENU_MODS_FPS60, UI_MENU_MODS_FPS60_DESC, fps)) go_to(TAB_GAME, "TOTK_FPS_LIMIT");
}

static void rows_mods(void) {
    opt_group(UI_MENU_MODS_INSTALLED);
    int n = mods_count();
    if (!n) opt_text(UI_MENU_MODS_NONE);
    const char *after = mods_changed() ? menu_text(UI_MENU_AFTER_RESTART) : nullptr;
    for (int i = 0; i < n; i++) {
        const ModInfo *m = mods_at(i);
        char id[32], desc[1536];
        snprintf(id, sizeof id, "##mod%d", i);
        char over[512] = "", other[512] = "";
        if (m->overridden) snprintf(over, sizeof over, menu_text(UI_MENU_MODS_OVERRIDDEN), m->overridden, m->overridden_by);
        if (m->other_version) snprintf(other, sizeof other, menu_text(UI_MENU_MODS_OTHER_VERSION), m->other_version);
        char code[512] = "", problem[512] = "";
        if (m->nsets && m->overrides[0])
            snprintf(code, sizeof code, menu_text(UI_MENU_MODS_REPLACES_BUILTIN), m->nsets, m->overrides);
        else if (m->nsets || m->ndata)
            snprintf(code, sizeof code, menu_text(UI_MENU_MODS_EXEFS_ON), m->nsets + m->ndata);
        switch (m->problem) {
        case MOD_EMPTY: snprintf(problem, sizeof problem, "%s", menu_text(UI_MENU_MODS_EMPTY)); break;
        case MOD_PLUGIN: snprintf(problem, sizeof problem, "%s", menu_text(UI_MENU_MODS_SUBSDK)); break;
        case MOD_EXEFS_LATER: snprintf(problem, sizeof problem, "%s", menu_text(UI_MENU_MODS_EXEFS_LATER)); break;
        case MOD_EXEFS_UNSUPPORTED:
            snprintf(problem, sizeof problem, menu_text(UI_MENU_MODS_EXEFS_UNSUPPORTED), m->note);
            break;
        case MOD_EXEFS_OTHER: snprintf(problem, sizeof problem, "%s", menu_text(UI_MENU_MODS_EXEFS_OTHER)); break;
        case MOD_BAD_NAME: snprintf(problem, sizeof problem, "%s", menu_text(UI_MENU_MODS_BAD_NAME)); break;
        default: break;
        }
        int k = snprintf(desc, sizeof desc, menu_text(UI_MENU_MODS_ROW_DESC), m->replaced, m->added);
        const char *parts[] = {over, other, code, problem, menu_text(UI_MENU_MODS_MOVE_HINT)};
        for (const char *part : parts)
            if (*part && k >= 0 && k < (int)sizeof desc) k += snprintf(desc + k, sizeof desc - k, "\n\n%s", part);
        const char *note = m->enabled && m->problem != MOD_OK ? menu_text(UI_MENU_MODS_UNUSED) : after;
        int s = opt_text_row(id, m->name, menu_text(m->enabled ? UI_MENU_ON : UI_MENU_OFF), note, desc, true);
        if (s == 2 || s == -1 || s == 1) {
            mods_set_enabled(i, !m->enabled);
            opt_save_soon();
        } else if ((s == 3 && i > 0) || (s == 4 && i + 1 < n)) {
            int to = s == 3 ? i - 1 : i + 1;
            mods_move(i, to - i);
            snprintf(id, sizeof id, "##mod%d", to);
            opt_focus_key(id);   // the cursor follows the mod
            opt_save_soon();
        }
    }
    bool rebuild =
        rebuild_pending() && opt_button("##restart", UI_MENU_MODS_REBUILD, UI_MENU_MODS_REBUILD_DESC);
    static uint64_t open_failed;   // plat_now_ns until which the button says it failed
    if (opt_button("##mods_open", UI_MENU_MODS_OPEN, UI_MENU_MODS_OPEN_DESC,
                   plat_now_ns() < open_failed ? menu_text(UI_MENU_ACTION_FAILED) : "")) {
        bool ok = mods_dir()[0] != 0;
        if (ok) plat_file_mkdir_p(mods_dir());
        if (!ok || !plat_open_folder(mods_dir())) open_failed = plat_now_ns() + 3000000000ull;
    }
    mods_builtin_rows();
    if (rebuild) restart_rebuild = g_ask_restart = true;
}

// ---- search: a field beside the title. While it holds a query, one page lists the matching rows of every tab, under the
// tabs' names, in place of the tab bar; the rows work there as on their tabs. Ctrl+F or a click types into the field; ZL
// opens the on-screen keyboard (layout_kbd), as does the field on a gamepad.
static bool g_search_active;   // the field had the keyboard last frame
static bool g_search_kbd;      // the on-screen keyboard is up for the search (present path only)
static void search_kbd_open(void);
static const char *pad_zl(void);

static void rows_of(int tab) {
    switch (tab) {
    case TAB_SCREEN: rows_screen(); break;
    case TAB_GAME: rows_game(); break;
    case TAB_SOUND: rows_sound(); break;
    case TAB_CONTROLS: rows_controls(); break;
    case TAB_MENU: rows_menu(); break;
    case TAB_ADVANCED: rows_advanced(); break;
    case TAB_MODS: rows_mods(); break;
    }
}

static void after_of(int tab) {
    if (tab == TAB_CONTROLS) binds_after_page();
    if (tab == TAB_CONTROLS || tab == TAB_MODS) after_restart_rows();
    if (tab == TAB_ADVANCED) after_advanced();
}

static void search_results(float scale) {
    opt_begin("##results", scale);
    opt_set_filter(g_search);
    for (int k = 0; k < TAB_COUNT; k++) {
        opt_search_section(kTabNames[k]);
        ImGui::PushID(k);
        rows_of(k);
        ImGui::PopID();
    }
    if (!opt_drawn_count()) {
        opt_set_filter(nullptr);
        opt_text(UI_MENU_SEARCH_NONE);
    }
    opt_end();
    binds_after_page();
    after_restart_rows();
    after_advanced();
}

// The field and its clear button on the title line, between x0 and x1 (window coordinates).
static void search_field(float x0, float x1, float scale, bool modal) {
    ImGuiIO &io = ImGui::GetIO();
    const ImGuiStyle &st = ImGui::GetStyle();
    float clear_w = g_search[0] ? ImGui::GetFrameHeight() + st.ItemInnerSpacing.x : 0;
    float w = fminf(x1 - x0 - clear_w, 460 * scale);
    if (w < 80 * scale) return;
    ImGui::SameLine(x0 + (x1 - x0 - clear_w - w) * 0.5f);
    char hint[128];
    snprintf(hint, sizeof hint, "%s  (%s)", menu_text(UI_MENU_SEARCH_HINT),
             g_last_pad.load() ? pad_zl() : "Ctrl+F");
    if (!modal && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        ImGui::FocusWindow(ImGui::GetCurrentWindow());   // from a row (in the page's child window) too
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(w);
    // the menu's cursor starts on the first row, not on the field or its button
    ImGui::PushItemFlag(ImGuiItemFlags_NoNavDefaultFocus, true);
    ImGui::InputTextWithHint("##query", hint, g_search, sizeof g_search, ImGuiInputTextFlags_EscapeClearsAll);
    g_search_active = ImGui::IsItemActive();
    // typed keys reach ImGui from the Win32 window only: a gamepad (and the SDL window) types on the screen keyboard
#ifdef _WIN32
    bool screen_kbd = g_last_pad.load() != 0;
#else
    bool screen_kbd = true;
#endif
    if (ImGui::IsItemActivated() && screen_kbd) {
        ImGui::ClearActiveID();
        g_search_active = false;
        search_kbd_open();
    }
    // Enter or down from the field: the cursor goes to the first result
    bool down = g_search_active && ImGui::IsKeyPressed(ImGuiKey_DownArrow, false);
    if (down || (ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Enter, false))) {
        if (down) ImGui::ClearActiveID(), g_search_active = false;
        if (g_search[0]) opt_focus_first();
        else g_focus_page = g_tab;
    }
    if (g_search[0]) {
        ImGui::SameLine(0, st.ItemInnerSpacing.x);
        if (ImGui::Button("\xC3\x97##query_clear", ImVec2(ImGui::GetFrameHeight(), 0))) g_search[0] = 0;
    }
    ImGui::PopItemFlag();
}

// ---- the window: title, search, tabs (L / R or Q / E switch), the page, and the bottom row with "Continue" and "Quit
// game". B on the gamepad and Esc clear the search, then close it.
static void layout_menu(uint32_t w, uint32_t h, float scale) {
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)w, (float)h), IM_COL32(0, 0, 0, 120));
    float ww = fminf(w * 0.88f, 1400 * scale), wh = fminf(h * 0.86f, 820 * scale);
    ImGui::SetNextWindowPos(ImVec2(w * 0.5f, h * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ww, wh), ImGuiCond_Always);
    ImGui::Begin("##menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextColored(ImVec4(0.89f, 0.72f, 0.36f, 1), "%s", menu_text(UI_MENU_TITLE));
    // the project and the game version, right-aligned on the title line: what a bug report needs first. The runtime's
    // own version (rt_port_version) stays in the log and the Advanced tab.
    char version[96];
    snprintf(version, sizeof version, "Lumen Recast 0.1 \xC2\xB7 Z-A 2.0.2");
    bool modal = g_modal || binds_modal();
    bool typing = g_search_active || ImGui::GetIO().WantTextInput;
    ImGui::SameLine(0, 0);
    float title_end = ImGui::GetCursorPosX() + ImGui::GetStyle().ItemSpacing.x * 2;
    float version_x = ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - ImGui::CalcTextSize(version).x;
    ImGui::NewLine();
    ImGui::SameLine(version_x);
    ImGui::TextDisabled("%s", version);
    ImGui::SameLine(0, 0);
    search_field(title_end, version_x - ImGui::GetStyle().ItemSpacing.x * 2, scale, modal);
    if (!modal && !typing && ImGui::IsKeyPressed(ImGuiKey_GamepadL2, false)) search_kbd_open();

    int step = modal || typing                                                                           ? 0
             : ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
             : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1
                                                                                                         : 0;
    if (step) {
        g_tab_request = (g_tab + step + TAB_COUNT) % TAB_COUNT;
    }
    if (g_tab_request >= 0) {
        g_focus_page = g_tab_request;   // the new page's first row takes the cursor
        g_search[0] = 0;                // a tab was asked for: the search ends
    }

    const ImGuiStyle &st = ImGui::GetStyle();
    float bottom = ImGui::GetFrameHeight() + st.ItemSpacing.y * 2;
    g_modal = false;   // set again below by a confirmation that is open
    if (g_search[0]) {
        ImGui::Spacing();
        opt_reserve_bottom(bottom);
        search_results(scale);
    } else if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_NoTabListScrollingButtons)) {
        for (int k = 0; k < TAB_COUNT; k++) {
            char label[128];
            snprintf(label, sizeof label, "  %s  ###tab%d", menu_text(kTabNames[k]), k);   // the id stays per language
            // dark text on the gold of the selected tab (the shown tab is last frame's g_tab, or the requested one)
            bool sel = g_tab_request >= 0 ? g_tab_request == k : g_tab == k;
            if (sel) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.11f, 0.09f, 0.04f, 1));
            bool shown = ImGui::BeginTabItem(label, nullptr, g_tab_request == k ? ImGuiTabItemFlags_SetSelected : 0);
            if (sel) ImGui::PopStyleColor();
            if (!shown) continue;
            g_tab = k;
            if (g_focus_page == k) {
                opt_focus_first();
                g_focus_page = -1;
            }
            ImGui::Spacing();
            // the page's rows are a NavFlattened child of this window itself: ImGui clips the items of a direct child
            // only, so behind a second child level the rows scrolled out above the tabs won D-pad moves from the
            // buttons and the tabs (up from "Continue" went to the tabs, down from the tabs to "Continue")
            opt_reserve_bottom(bottom);
            static const char *const ids[TAB_COUNT] = {"##screen", "##game", "##sound", "##controls",
                                                       "##menu",   "##advanced", "##mods"};
            opt_begin(ids[k], scale);
            rows_of(k);
            opt_end();
            after_of(k);
            ImGui::EndTabItem();
        }
        g_tab_request = -1;
        ImGui::EndTabBar();
    }

    // bottom row: the save status on the left, the two buttons on the right
    ImGui::Spacing();
    float y = ImGui::GetCursorPosY();
    if (!cfg_last_save_ok()) {   // stays until a save succeeds; the settings hold for the session
        ImGui::SetCursorPosY(y + st.FramePadding.y);
        ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1), "%s", menu_text(UI_MENU_SAVE_FAILED));
    }
    const char *cont = menu_text(UI_MENU_CONTINUE), *quit = menu_text(UI_MENU_QUIT);
    float bw = fmaxf(ImGui::CalcTextSize(cont).x, ImGui::CalcTextSize(quit).x) + st.FramePadding.x * 4;
    ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - st.WindowPadding.x - bw * 2 - st.ItemSpacing.x, y));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.89f, 0.72f, 0.36f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.96f, 0.81f, 0.48f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.82f, 0.64f, 0.29f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.11f, 0.09f, 0.04f, 1));
    if (ImGui::Button(cont, ImVec2(bw, 0))) set_open(0);
    ImGui::PopStyleColor(4);
    ImGui::SameLine();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.07f, 0.09f, 0.13f, 0.85f));
    if (ImGui::Button(quit, ImVec2(bw, 0))) gfx_window_request_close();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    bool was_modal = g_modal || binds_modal() || g_search_kbd;
    // Esc in the field is the field's own (it clears the text, then leaves it)
    if (!was_modal && ((ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !typing && !g_search_active) ||
                       ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))) {
        if (g_search[0]) g_search[0] = 0, g_focus_page = g_tab;
        else set_open(0);
    }
    ImGui::End();
}

static int g_save_pending;   // a changed setting still waits for its write to lumen.ini (opt_save_tick)

// ---- the performance overlay (TOTK_PERF_OVERLAY), in the top right corner. "fps": the frame rate over the presents of
// the last half second. "full": a panel of perfmon.c's numbers, in the style of SavageWindRecomp's perf_overlay_draw
// (menu.mm): the machine's load and temperatures, the frame rate and frame times with a graph, the render thread's waits.
// Off, it costs a cfg_version load per present.
static unsigned g_perf_ver = ~0u;
static int g_perf_mode;                  // 0 off, 1 fps, 2 full
static std::atomic<int> g_perf_save;     // F10 changed the mode: lumen.ini is written on the present thread
static uint64_t g_perf_last_ns, g_perf_win_ns, g_perf_max_ns;
static int g_perf_frames;
static char g_perf_text[96];

static int perf_mode_of(const char *s) { return !strcmp(s, "full") ? 2 : !strcmp(s, "fps") ? 1 : 0; }

extern "C" void menu_perf_cycle(void) {
    static const char *const modes[] = {"off", "fps", "full"};
    cfg_set("TOTK_PERF_OVERLAY", modes[(perf_mode_of(cfg_value("TOTK_PERF_OVERLAY")) + 1) % 3]);
    g_perf_save.store(1);
}

// The device the game renders on, for perfmon's GPU counters (by LUID), NVML (by name) and ADL (by PCI bus, else
// name); once, before full mode.
static void perf_gpu_once(const MenuTarget *t) {
    static bool done;
    if (done) return;
    done = true;
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(t->phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = (VkExtensionProperties *)calloc(ne ? ne : 1, sizeof *ep);
    bool has_bus = false;
    if (ep && vkEnumerateDeviceExtensionProperties(t->phys, NULL, &ne, ep) >= 0)
        for (uint32_t i = 0; i < ne && !has_bus; i++) has_bus = !strcmp(ep[i].extensionName, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME);
    free(ep);
    VkPhysicalDevicePCIBusInfoPropertiesEXT bus = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT};
    VkPhysicalDeviceIDProperties id = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, has_bus ? &bus : nullptr};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    vkGetPhysicalDeviceProperties2(t->phys, &p2);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(t->phys, &mp);
    uint64_t vram = 0;
    for (uint32_t h = 0; h < mp.memoryHeapCount; h++)
        if (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) vram += mp.memoryHeaps[h].size;
    perfmon_set_gpu(p2.properties.deviceName, id.deviceLUIDValid ? id.deviceLUID : NULL, has_bus ? (int)bus.pciBus : -1,
                    (float)(vram >> 20));
}

static void perf_tick(uint64_t now, const MenuTarget *t) {
    if (cfg_version() != g_perf_ver) {
        g_perf_ver = cfg_version();
        int m = perf_mode_of(cfg_value("TOTK_PERF_OVERLAY"));
        if (m != g_perf_mode) {
            g_perf_last_ns = 0, g_perf_text[0] = 0;
            if (m == 2) perf_gpu_once(t);
            perfmon_mode(m);
        }
        g_perf_mode = m;
    }
    if (g_perf_mode != 1) return;
    uint64_t d = now - g_perf_last_ns;
    if (!g_perf_last_ns || d > 2000000000ull) {   // first frame, or a stall the window should not average in
        g_perf_win_ns = g_perf_max_ns = 0;
        g_perf_frames = 0;
    } else {
        g_perf_win_ns += d;
        g_perf_frames++;
        if (d > g_perf_max_ns) g_perf_max_ns = d;
        if (g_perf_win_ns >= 500000000ull) {
            snprintf(g_perf_text, sizeof g_perf_text, menu_text(UI_PERF_LINE_FPS), g_perf_frames * 1e9 / g_perf_win_ns);
            g_perf_win_ns = g_perf_max_ns = 0;
            g_perf_frames = 0;
        }
    }
    g_perf_last_ns = now;
}

// The panel keeps its width while the numbers change: every column is as wide as the widest text it can show, measured
// on samples of 8s (Roboto's digits share one width), and the numbers are right-aligned in it.
struct PerfCol { UiTextId fmt; float sample; };

static float perf_text_w(UiTextId fmt, float v) {
    char b[64];
    snprintf(b, sizeof b, menu_text(fmt), v);
    return ImGui::CalcTextSize(b).x;
}

// A fixed column as wide as the widest of the formats (with their samples) and labels given.
static void perf_column(const char *id, const PerfCol *cols, int n, const UiTextId *labels = nullptr, int nl = 0) {
    float w = ImGui::CalcTextSize(menu_text(UI_MENU_OV_NONE)).x;
    for (int i = 0; i < n; i++) w = fmaxf(w, perf_text_w(cols[i].fmt, cols[i].sample));
    for (int i = 0; i < nl; i++) w = fmaxf(w, ImGui::CalcTextSize(menu_text(labels[i])).x);
    ImGui::TableSetupColumn(id, ImGuiTableColumnFlags_WidthFixed, w);
}

static void perf_right(const char *s, bool dim) {
    float pad = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(s).x;
    if (pad > 0) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad);
    if (dim) ImGui::TextDisabled("%s", s);
    else ImGui::TextUnformatted(s);
}

// One cell of the full panel's table: fmt (a catalog format, one number) with v, or "-" when the machine gives none.
static void perf_cell(UiTextId fmt, float v) {
    ImGui::TableNextColumn();
    if (v < 0) return perf_right(menu_text(UI_MENU_OV_NONE), true);
    char b[64];
    snprintf(b, sizeof b, menu_text(fmt), v);
    perf_right(b, false);
}

static void perf_label(UiTextId label, const ImVec4 &c) {
    ImGui::TableNextColumn();
    ImGui::TextColored(c, "%s", menu_text(label));
}

static float perf_gb(float mb) { return mb < 0 ? -1 : mb / 1024; }

// The picture lines: the window, the game image the present shows and the 3D scene it holds (resolution.c), how the
// present scales the image to the window (gfx_present.c, the last present), the frame limit and the presentation mode
// in use.
static void perf_picture(const MenuTarget *t, const ImVec4 &c) {
    unsigned out[2], scene[2];
    res_sizes(out, scene);
    char v[6][64];
    snprintf(v[0], sizeof v[0], menu_text(UI_MENU_OV_FMT_SIZE), t->width, t->height);
    snprintf(v[1], sizeof v[1], menu_text(UI_MENU_OV_FMT_SIZE), (unsigned)t->image_w, (unsigned)t->image_h);
    snprintf(v[2], sizeof v[2], menu_text(UI_MENU_OV_FMT_SCENE), scene[0], scene[1], scene[0] * 100.0 / out[0]);
    if (t->scaler == 2) {
        int s = cfg_int("TOTK_SHARPNESS");
        snprintf(v[3], sizeof v[3], menu_text(UI_MENU_OV_FMT_FSR), s < 0 ? 0 : s > 100 ? 100 : s);
    } else {
        // FSR enlarges only (vk_fsr_record): an image larger than the window is shrunk by the blit even with FSR selected
        int down = t->scaler == 1 && !strcmp(cfg_value("TOTK_UPSCALER"), "fsr") &&
                   (t->image_w > (int)t->width || t->image_h > (int)t->height);
        snprintf(v[3], sizeof v[3], "%s",
                 menu_text(down ? UI_MENU_OV_SCALE_DOWN : t->scaler ? UI_MENU_OV_SCALE_BILINEAR : UI_MENU_OV_SCALE_NONE));
    }
    double hz = frame_step_limit_hz();
    snprintf(v[4], sizeof v[4], "%s", menu_text(UI_MENU_OV_NONE));
    if (hz > 0) snprintf(v[4], sizeof v[4], menu_text(UI_MENU_OV_FPS), hz);
    const char *pm = present_name(gfx_window_present_mode());
    snprintf(v[5], sizeof v[5], "%s", pm ? pm : menu_text(UI_MENU_OV_NONE));
    static const UiTextId labels[6] = {UI_MENU_OV_WINDOW, UI_MENU_OV_OUTPUT, UI_MENU_OV_SCENE,
                                       UI_MENU_OV_SCALING, UI_MENU_OV_LIMIT, UI_MENU_OV_PRESENT};
    if (!ImGui::BeginTable("##perfp", 2, ImGuiTableFlags_SizingFixedFit)) return;
    float vw = 0;
    for (auto &s : v) vw = fmaxf(vw, ImGui::CalcTextSize(s).x);
    ImGui::TableSetupColumn("##p0", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##p1", ImGuiTableColumnFlags_WidthFixed, vw);
    for (int i = 0; i < 6; i++) {
        perf_label(labels[i], c);
        ImGui::TableNextColumn();
        perf_right(v[i], false);
    }
    ImGui::EndTable();
}

static void perf_full_draw(const MenuTarget *t, float scale) {
    float w = (float)t->width;
    PerfStats s;
    perfmon_snapshot(&s);
    ImGui::SetNextWindowPos(ImVec2(w - 12 * scale, 12 * scale), ImGuiCond_Always, ImVec2(1, 0));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##perf", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    // under the menu while it is open (the settings stay readable), else over everything
    if (g_open.load(std::memory_order_relaxed)) ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
    else ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::SetWindowFontScale(0.72f);
    const ImVec4 gpu_c(0.55f, 0.83f, 0.31f, 1), cpu_c(0.18f, 0.59f, 0.80f, 1), ram_c(0.80f, 0.45f, 0.70f, 1),
        fps_c(0.95f, 0.95f, 0.95f, 1), wait_c(0.93f, 0.76f, 0.33f, 1), pic_c(0.62f, 0.70f, 0.95f, 1);
    // the port version and the game update first, so a screenshot in a bug report carries both; formatted once per
    // menu language
    static char ver[96];
    static const char *ver_fmt;
    if (ver_fmt != menu_text(UI_MENU_VERSION)) {
        ver_fmt = menu_text(UI_MENU_VERSION);
        char game[16];
        snprintf(game, sizeof game, "%d.%d.%d", rt_game_version / 100, rt_game_version / 10 % 10, rt_game_version % 10);
        snprintf(ver, sizeof ver, ver_fmt, rt_port_version, game);
    }
    ImGui::TextDisabled("%s", ver);
    if (ImGui::BeginTable("##perft", 4, ImGuiTableFlags_SizingFixedFit)) {
        static const UiTextId labels[] = {UI_MENU_OV_GPU, UI_MENU_OV_VRAM, UI_MENU_OV_CPU, UI_MENU_OV_RAM,
                                          UI_MENU_OV_FPS_LABEL, UI_MENU_OV_FRAME_LABEL};
        static const PerfCol c1[] = {{UI_MENU_OV_FMT_PCT, 100}, {UI_MENU_OV_FMT_GB, 888.8f}, {UI_MENU_OV_FMT_FPS, 888},
                                     {UI_MENU_OV_FRAME_MS, 888.8f}};
        static const PerfCol c2[] = {{UI_MENU_OV_FMT_TEMP, 188}, {UI_MENU_OV_FMT_GB_OF, 888.8f}, {UI_MENU_OV_LOW1, 888},
                                     {UI_MENU_OV_MAX_MS, 8888.8f}};
        static const PerfCol c3[] = {{UI_MENU_OV_FMT_POWER, 888}, {UI_MENU_OV_FMT_MHZ, 8888}, {UI_MENU_OV_GAME_PCT, 100},
                                     {UI_MENU_OV_GAME_GB, 888.8f}, {UI_MENU_OV_LOW01, 888}};
        perf_column("##c0", nullptr, 0, labels, 6);
        perf_column("##c1", c1, 4);
        perf_column("##c2", c2, 4);
        perf_column("##c3", c3, 5);
        perf_label(UI_MENU_OV_GPU, gpu_c);
        perf_cell(UI_MENU_OV_FMT_PCT, s.gpu_pct);
        perf_cell(UI_MENU_OV_FMT_TEMP, s.gpu_temp_c);
        perf_cell(UI_MENU_OV_FMT_POWER, s.gpu_power_w);
        perf_label(UI_MENU_OV_VRAM, gpu_c);
        perf_cell(UI_MENU_OV_FMT_GB, perf_gb(s.vram_used_mb));
        perf_cell(UI_MENU_OV_FMT_GB_OF, perf_gb(s.vram_total_mb));
        perf_cell(UI_MENU_OV_FMT_MHZ, s.gpu_clock_mhz);
        perf_label(UI_MENU_OV_CPU, cpu_c);
        perf_cell(UI_MENU_OV_FMT_PCT, s.cpu_total_pct);
        perf_cell(UI_MENU_OV_FMT_TEMP, s.cpu_temp_c);
        perf_cell(UI_MENU_OV_GAME_PCT, s.cpu_game_pct);
        perf_label(UI_MENU_OV_RAM, ram_c);
        perf_cell(UI_MENU_OV_FMT_GB, perf_gb(s.ram_used_mb));
        perf_cell(UI_MENU_OV_FMT_GB_OF, perf_gb(s.ram_total_mb));
        perf_cell(UI_MENU_OV_GAME_GB, perf_gb(s.ram_game_mb));
        ImGui::TableNextRow(ImGuiTableRowFlags_None, 6 * scale);   // a gap between the machine and the frames
        // the frames: the rate over the last second with the lows over the last ten seconds, then the frame times
        perf_label(UI_MENU_OV_FPS_LABEL, fps_c);
        perf_cell(UI_MENU_OV_FMT_FPS, s.fps);
        perf_cell(UI_MENU_OV_LOW1, s.low1_fps);
        perf_cell(UI_MENU_OV_LOW01, s.low01_fps);
        perf_label(UI_MENU_OV_FRAME_LABEL, fps_c);
        perf_cell(UI_MENU_OV_FRAME_MS, s.frame_ms_avg);
        perf_cell(UI_MENU_OV_MAX_MS, s.frame_ms_max);
        ImGui::TableNextColumn();
        ImGui::EndTable();
    }
    float top = s.frame_ms_max > 50 ? s.frame_ms_max : 50;
    // as wide as the panel the tables size; the plot does not count toward that width, so the panel can still shrink
    ImGuiWindow *win = ImGui::GetCurrentWindow();
    float max_x = win->DC.CursorMaxPos.x;
    ImGui::PlotLines("##ft", s.frame_ms, PERF_HISTORY, 0, nullptr, 0, top, ImVec2(-FLT_MIN, 48 * scale));
    win->DC.CursorMaxPos.x = max_x;
    // per frame, averaged over the last half second; the labels' column stretches, so the numbers end at the panel's
    // right edge, and the table still asks for no more than its widest label and number
    if (ImGui::BeginTable("##perfw", 2, ImGuiTableFlags_SizingFixedFit)) {
        static const PerfCol c1[] = {{UI_MENU_OV_FMT_MS, 888.88f}, {UI_MENU_OV_PER_FRAME, 888.8f}};
        ImGui::TableSetupColumn("##w0", ImGuiTableColumnFlags_WidthStretch);
        perf_column("##w1", c1, 2);
        perf_label(UI_MENU_OV_REPLAY, wait_c);
        perf_cell(UI_MENU_OV_FMT_MS, s.replay_ms);
        perf_label(UI_MENU_OV_GPU_TIME, wait_c);
        perf_cell(UI_MENU_OV_FMT_MS, s.gpu_ms);
        perf_label(UI_MENU_OV_PIPE_WAIT, wait_c);
        perf_cell(UI_MENU_OV_FMT_MS, s.pipe_wait_ms);
        perf_label(UI_MENU_OV_SHADER_WAIT, wait_c);
        perf_cell(UI_MENU_OV_FMT_MS, s.xlate_ms);
        perf_label(UI_MENU_OV_TEX_UPLOADS, wait_c);
        perf_cell(UI_MENU_OV_PER_FRAME, s.tex_uploads);
        ImGui::EndTable();
    }
    perf_picture(t, pic_c);
    if (s.gpu_name[0]) ImGui::TextDisabled("%s", s.gpu_name);
    if (s.cpu_name[0]) ImGui::TextDisabled("%s", s.cpu_name);
    ImGui::End();
}

static void perf_draw(const MenuTarget *t, float scale) {
    if (g_perf_mode == 2) return perf_full_draw(t, scale);
    float w = (float)t->width;
    if (!g_perf_mode || !g_perf_text[0]) return;
    // with the menu open: under its window, over the dimming layout_menu drew before
    ImDrawList *dl = g_open.load(std::memory_order_relaxed) ? ImGui::GetBackgroundDrawList() : ImGui::GetForegroundDrawList();
    ImVec2 sz = ImGui::CalcTextSize(g_perf_text);
    float pad = 6 * scale;
    ImVec2 p(w - 12 * scale - sz.x - pad * 2, 12 * scale);   // the top right corner: the game's HUD leaves it empty
    dl->AddRectFilled(p, ImVec2(p.x + sz.x + pad * 2, p.y + sz.y + pad * 2), IM_COL32(0, 0, 0, 150), 4 * scale);
    dl->AddText(ImVec2(p.x + pad, p.y + pad), IM_COL32(255, 255, 255, 235), g_perf_text);
}

// A save Commit that could not be written (fs_host.c): the game believes it saved, so the warning stays over the game,
// top centre, until a retry or a later Commit succeeds.
static void save_warning_draw(const MenuTarget *t, float scale) {
    if (!fs_save_failed()) return;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    const char *text = menu_text(UI_MENU_GAME_SAVE_FAILED);
    float wrap = (float)t->width * 0.9f, pad = 10 * scale;
    ImVec2 sz = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, wrap, text);
    ImVec2 p(((float)t->width - sz.x) * 0.5f - pad, 48 * scale);
    dl->AddRectFilled(p, ImVec2(p.x + sz.x + pad * 2, p.y + sz.y + pad * 2), IM_COL32(120, 20, 20, 235), 6 * scale);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + pad, p.y + pad), IM_COL32(255, 255, 255, 255), text,
                NULL, wrap);
}

// ---- the name entry (nn::swkbd::ShowKeyboard, swkbd.c): an on-screen keyboard inside the game window, drawn by this
// overlay while the guest thread that called waits in menu_kbd_run. The layout and look follow Hexveil's keyboard
// (runtime/ui/osk.mm, https://github.com/Hexveil404/PokeZ-ARecomp, MIT; Hexveil is built on Peiikai's LASRecomp, MIT,
// Copyright (c) 2026 Peiikai): a dark panel, the title in gold, a grid of keys, abc / Space / Delete / Cancel / OK, the
// orange selection frame, the button hints and the counter. Ours adds a Russian tab (А-Я, Ё; L / R or the RU / EN
// key), hints that follow the input in use (keyboard, Xbox, PlayStation or Nintendo pad) and typing from the physical
// keyboard in any layout (window messages WM_CHAR -> menu_event_char).
static struct {
    SwkbdRequest req;
    uint16_t text[KB_LIMIT + 2];
    int n;
    int ru, lower;
    bool appearing, kbd_nav_was;
} K;
static std::atomic<uint64_t> g_kbd_frames;   // present path: once per overlay frame while the entry is up

static bool kbd_ru_ui(void) { return !strncmp(ov_language(), "ru", 2); }
static uint16_t kbd_lower(uint16_t c) {
    if (c >= 'A' && c <= 'Z') return (uint16_t)(c + 32);
    if (c >= 0x410 && c <= 0x42F) return (uint16_t)(c + 0x20);
    if (c == 0x401) return 0x451;
    return c;
}
static void kbd_add(uint16_t c) {
    if (K.n + 1 > K.req.max_len || !swkbd_allowed(c, K.req.disabled, K.req.numeric)) return;
    K.text[K.n++] = c;
}
static void kbd_add_any(uint32_t c) {   // a typed character (a UTF-32 unit from ImGui): pairs go in whole
    if (c < 0x20 || c == 0x7f || (c >= 0x80 && c < 0xa0) || c == 0xfffd) return;
    if (c < 0x10000) { kbd_add((uint16_t)c); return; }
    if (K.n + 2 > K.req.max_len) return;
    c -= 0x10000;
    K.text[K.n++] = (uint16_t)(0xd800 + (c >> 10));
    K.text[K.n++] = (uint16_t)(0xdc00 + (c & 0x3ff));
}
static void kbd_del(void) {
    if (K.n > 0) K.n--;
    if (K.n > 0 && K.text[K.n] >= 0xdc00 && K.text[K.n] < 0xe000 && K.text[K.n - 1] >= 0xd800 && K.text[K.n - 1] < 0xdc00) K.n--;
}

// The button names on screen: the pad's confirm (A) / back (B) / OK buttons by the prompt style, its shoulder buttons.
struct KbdPad { const char *confirm, *back, *ok, *l, *r, *zl; };
static KbdPad kbd_pad(void) {
    int style = input_prompts_resolve(input_prompts_pick(cfg_value("TOTK_PROMPTS"), cfg_value("TOTK_PAD_LAYOUT")));
    int layout = input_pad_layout();
    if (style == PROMPTS_PC || style == PROMPTS_AUTO) {   // the pad's own labels: the south / east button that the game's A / B are on
        int a = layout == PAD_LAYOUT_NINTENDO ? PAD_EAST : PAD_SOUTH;
        style = input_pad_label(a) == PAD_LABEL_CROSS ? PROMPTS_PS : layout == PAD_LAYOUT_NINTENDO ? PROMPTS_NINTENDO : PROMPTS_XBOX;
    }
    if (style == PROMPTS_PS) return {menu_text(UI_PAD_CROSS), menu_text(UI_PAD_CIRCLE), "Options", "L1", "R1", "L2"};
    if (style == PROMPTS_XBOX) return {"A", "B", "Menu", "LB", "RB", "LT"};
    return {"A", "B", "+", "L", "R", "ZL"};
}

static const char *pad_zl(void) { return kbd_pad().zl; }

// The keyboard over the menu for the search field: it starts with the query and writes it back on OK.
static void search_kbd_open(void) {
    if (g_search_kbd || g_kbd.load() == 1) return;
    memset(&K.req, 0, sizeof K.req);
    K.req.max_len = 32;
    swkbd_utf8_to_utf16(menu_text(UI_MENU_SEARCH_TITLE), K.req.prompt, 0x100);
    static uint16_t initial[sizeof g_search];
    swkbd_utf8_to_utf16(g_search, initial, sizeof g_search - 1);
    for (K.n = 0; initial[K.n] && K.n < K.req.max_len; K.n++) K.text[K.n] = initial[K.n];
    K.ru = !strcmp(menu_text(UI_MENU_OFF), ui_text_in("ru", UI_MENU_OFF));
    K.lower = 1;
    K.appearing = true;
    g_search_kbd = true;
}

// OK (result 1) takes the text as the query and puts the cursor on the first result; cancel leaves the query as it was.
static void search_kbd_done(int result) {
    g_search_kbd = false;
    if (result > 0) swkbd_utf16_to_utf8(K.text, (size_t)K.n, g_search, sizeof g_search);
    if (g_search[0]) opt_focus_first();
    else g_focus_page = g_tab;
}

static bool kbd_button(const char *label, float w, float h, bool gold = false, bool dis = false) {
    if (gold) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.93f, 0.70f, 0.20f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.80f, 0.35f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.58f, 0.12f, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.12f, 0.09f, 0.02f, 1));
    }
    if (dis) ImGui::BeginDisabled();
    bool r = ImGui::Button(label, ImVec2(w, h));
    if (dis) ImGui::EndDisabled();
    if (gold) ImGui::PopStyleColor(4);
    return r;
}

// Returns 0 while open, 1 on OK, -1 on cancel. For the game's name entry (swkbd) and the menu's search.
static int layout_kbd(uint32_t w, uint32_t h, float scale) {
    ImGuiIO &io = ImGui::GetIO();
    const bool ru_ui = g_search_kbd ? !strcmp(menu_text(UI_MENU_OFF), ui_text_in("ru", UI_MENU_OFF)) : kbd_ru_ui();
    const bool pad = g_last_pad.load() != 0 || cfg_get("TOTK_SWKBD_DEMO_PAD");   // (the env: test shots of the pad hints)
    if (K.appearing && (io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard)) {
        // typed keys are text: Space / Enter / arrows must not also press the key that has the cursor
        io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
        K.kbd_nav_was = true;
    }
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)w, (float)h), IM_COL32(0, 0, 0, 150));
    int result = 0;
    const KbdPad pn = kbd_pad();
    ImGuiID own = ImGui::GetID("##kbdkeys");
    ImGui::SetKeyOwner(ImGuiKey_GamepadFaceRight, own);   // B deletes: ImGui's nav cancel must not see it
    // input: typed characters (any layout), Backspace, Enter, Esc, and the pad's B, Start, L1 / R1
    for (ImWchar c : io.InputQueueCharacters) kbd_add_any((uint32_t)c);
    io.InputQueueCharacters.resize(0);
    // the search: B with nothing left to delete goes back to the menu
    if (g_search_kbd && !K.n && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, ImGuiInputFlags_None, own)) result = -1;
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace, true) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, ImGuiInputFlags_Repeat, own))
        kbd_del();
    const bool can_ok = K.n >= K.req.min_len;
    if ((ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
         ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)) && can_ok)
        result = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) result = -1;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) K.ru ^= 1;

    const float k = 70 * scale, sp = ImGui::GetStyle().ItemSpacing.x;
    const float content = 10 * k + 9 * sp;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.075f, 0.082f, 0.110f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.17f, 0.19f, 0.25f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.30f, 0.38f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.93f, 0.60f, 0.15f, 1));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0.98f, 0.55f, 0.10f, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24 * scale, 20 * scale));
    ImGui::SetNextWindowPos(ImVec2(w * 0.5f, h * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(content + 48 * scale, 0), ImGuiCond_Always);
    ImGui::Begin("##kbd", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_AlwaysAutoResize);
    char title[0x101 * 3 + 1];
    if (K.req.prompt[0]) swkbd_utf16_to_utf8(K.req.prompt, 0x100, title, sizeof title);
    else snprintf(title, sizeof title, "%s", ui_text(UI_SWKBD_PROMPT));
    ImGui::SetWindowFontScale(1.3f);
    ImGui::TextColored(ImVec4(0.95f, 0.71f, 0.27f, 1), "%s", title);
    ImGui::SetWindowFontScale(1.0f);
    // the text: framed, large, with a blinking cursor
    char shown[KB_LIMIT * 3 + 4];
    if (K.req.password) {
        int m = K.n < KB_LIMIT ? K.n : KB_LIMIT;
        for (int i = 0; i < m; i++) shown[i] = '*';
        shown[m] = 0;
    } else {
        swkbd_utf16_to_utf8(K.text, (size_t)K.n, shown, sizeof shown - 4);
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.045f, 0.050f, 0.070f, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6 * scale);
    ImGui::BeginChild("##kbdtext", ImVec2(content, 58 * scale), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav);
    ImGui::SetWindowFontScale(1.6f);
    ImGui::SetCursorPosY((58 * scale - ImGui::GetTextLineHeight()) * 0.5f - 4 * scale);
    ImGui::TextUnformatted(shown);
    if (fmodf((float)ImGui::GetTime(), 1.0f) < 0.6f) { ImGui::SameLine(0, 2); ImGui::TextUnformatted("_"); }
    ImGui::SetWindowFontScale(1.0f);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // the grid
    static const char16_t *en[] = {u"ABCDEFGHIJ", u"KLMNOPQRST", u"UVWXYZ-.'!", u"0123456789", nullptr};
    static const char16_t *ru[] = {u"АБВГДЕЁЖЗИ", u"ЙКЛМНОПРСТ", u"УФХЦЧШЩЪЫЬ", u"ЭЮЯ-.'!", u"0123456789"};
    const char16_t **rows = K.ru ? ru : en;
    int id = 0;
    for (int row = 0; row < 5; row++) {
        if (!rows[row]) { ImGui::Dummy(ImVec2(content, k)); continue; }   // (the English tab has four rows: same height)
        for (int i = 0; rows[row][i]; i++) {
            if (i) ImGui::SameLine();
            uint16_t c = (uint16_t)rows[row][i];
            if (K.lower) c = kbd_lower(c);
            char lbl[24];
            uint16_t u[2] = {c, 0};
            swkbd_utf16_to_utf8(u, 1, lbl, 8);
            snprintf(lbl + strlen(lbl), 12, "##k%d", id++);
            if (K.appearing && !row && !i) {   // the cursor starts on the first key (a pad's player sees it at once)
                ImGui::SetKeyboardFocusHere();
                if (pad || (io.BackendFlags & ImGuiBackendFlags_HasGamepad)) ImGui::SetNavCursorVisible(true);
            }
            bool dis = !swkbd_allowed(c, K.req.disabled, K.req.numeric);
            if (kbd_button(lbl, k, k, false, dis)) kbd_add(c);
        }
    }
    // the last row: abc, language, Space, Delete, Cancel, OK (widths fill the grid)
    const float unit = (content - 5 * sp) / 10.0f;
    if (kbd_button(K.lower ? "ABC##case" : "abc##case", unit * 1.5f, k)) K.lower ^= 1;
    ImGui::SameLine();
    if (kbd_button(K.ru ? "ENG##lang" : "РУС##lang", unit * 1.5f, k)) K.ru ^= 1;
    ImGui::SameLine();
    if (kbd_button(ru_ui ? "Пробел##sp" : "Space##sp", unit * 2.0f, k, false, !swkbd_allowed(' ', K.req.disabled, K.req.numeric)))
        kbd_add(' ');
    ImGui::SameLine();
    if (kbd_button(ru_ui ? "Удалить##del" : "Delete##del", unit * 1.5f, k)) kbd_del();
    ImGui::SameLine();
    if (kbd_button(ru_ui ? "Отмена##cancel" : "Cancel##cancel", unit * 1.5f, k)) result = -1;
    ImGui::SameLine();
    if (kbd_button("OK##ok", unit * 2.0f, k, true, !can_ok)) result = 1;

    // the hints for the input in use, and the counter
    char hint[256];
    if (pad)
        snprintf(hint, sizeof hint, ru_ui ? "%s  буква      %s  удалить      %s  ОК      %s / %s  РУС / ENG"
                                          : "%s  type      %s  delete      %s  OK      %s / %s  RU / EN",
                 pn.confirm, pn.back, pn.ok, pn.l, pn.r);
    else
        snprintf(hint, sizeof hint, "%s", ru_ui ? "Enter  ОК      Esc  отмена      Backspace  удалить"
                                                : "Enter  OK      Esc  cancel      Backspace  delete");
    ImGui::TextDisabled("%s", hint);
    char count[32];
    snprintf(count, sizeof count, "%d / %d", K.n, K.req.max_len);
    ImGui::SameLine(content + ImGui::GetStyle().WindowPadding.x - ImGui::CalcTextSize(count).x);
    ImGui::TextDisabled("%s", count);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);
    K.appearing = false;
    if (result) {
        if (K.kbd_nav_was) io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        K.kbd_nav_was = false;
    }
    return result;
}

// Guest thread (swkbd_win.c / swkbd.c): shows the keyboard and waits for the answer. 1 OK (text in out, n units),
// 0 cancelled, -1 not available: the overlay did not come up (its set-up failed, or no frame is presented), the caller
// falls back to its window.
extern "C" int menu_kbd_run(const SwkbdRequest *req, uint16_t *out, size_t cap, size_t *n) {
    if (g_failed_flag()) return -1;
    plat_mutex_lock(&ev_lock);
    ev_n = 0;
    plat_mutex_unlock(&ev_lock);
    K.req = *req;
    if (K.req.max_len <= 0 || K.req.max_len > KB_LIMIT) K.req.max_len = KB_LIMIT;
    if (K.req.min_len < 0 || K.req.min_len > K.req.max_len) K.req.min_len = 0;
    K.n = 0;
    while (req->initial[K.n] && K.n < K.req.max_len) { K.text[K.n] = req->initial[K.n]; K.n++; }
    K.ru = kbd_ru_ui();
    K.lower = 0;
    K.appearing = true;
    g_kbd.store(1);
    g_reset.store(1);   // (after the state: a frame between the two must not take the reset with the entry still closed)
    uint64_t seen = g_kbd_frames.load(), t_seen = plat_now_ns();
    int ok = -1;
    for (;;) {
        int st = g_kbd.load();
        if (st != 1) { ok = st == 2; break; }
        uint64_t f = g_kbd_frames.load(), now = plat_now_ns();
        if (f != seen) seen = f, t_seen = now;
        // nothing draws it (no frame laid out for 5 s: the overlay failed, the window is minimised, nobody presents):
        // the caller's window takes over
        if (g_failed_flag() || now - t_seen > 5000000000ull) {
            int one = 1;
            if (g_kbd.compare_exchange_strong(one, 0)) {
                rt_log("swkbd: the on-screen keyboard is not being drawn; using the text window");
                return -1;
            }
        }
        plat_sleep_ms(8);
    }
    g_kbd.store(0);
    if (!menu_is_open()) input_menu(0);   // (the cursor Esc released, and the keys held for the answer, come back as after the menu)
    if (ok) {
        *n = (size_t)K.n < cap ? (size_t)K.n : cap;
        memcpy(out, K.text, *n * 2);
    }
    return ok;
}


// Test hook: TOTK_SWKBD_DEMO=<frame>[:<max length>] opens the name entry (as the game would) at that presented frame;
// TOTK_SWKBD_DEMO_SHOT=<path> saves one swapchain shot of it; the answer goes to the log.
static void kbd_demo(uint64_t frame, const char **shot) {
    static int state;   // 0 waiting, 1 started
    static uint64_t shot_at;
    const char *d = cfg_get("TOTK_SWKBD_DEMO");
    if (!d || !*d) return;
    if (!state && frame >= (uint64_t)atoll(d)) {
        state = 1;
        const char *c = strchr(d, ':');
        int max = c ? atoi(c + 1) : 12;
        std::thread([max] {
            static SwkbdRequest r;
            memset(&r, 0, sizeof r);
            r.max_len = max > 0 ? max : 12;
            swkbd_utf8_to_utf16(ui_text(UI_SWKBD_DEFAULT_NAME), r.initial, KB_LIMIT);
            swkbd_utf8_to_utf16(ui_text(UI_SWKBD_PROMPT), r.prompt, 0x100);
            uint16_t out[KB_LIMIT + 1];
            size_t n = 0;
            int rc = menu_kbd_run(&r, out, KB_LIMIT, &n);
            char u8[KB_LIMIT * 3 + 1];
            swkbd_utf16_to_utf8(out, n, u8, sizeof u8);
            rt_log("swkbd demo: result %d, %zu units: \"%s\"", rc, n, u8);
        }).detach();
    }
    const char *sp = cfg_get("TOTK_SWKBD_DEMO_SHOT");
    if (sp && *sp && g_kbd.load() == 1 && g_kbd_frames.load() >= (uint64_t)(cfg_get("TOTK_SWKBD_DEMO_SHOT_AFTER") ? atoi(cfg_get("TOTK_SWKBD_DEMO_SHOT_AFTER")) : 40) && !shot_at) { shot_at = frame; *shot = sp; }
}

extern "C" int menu_overlay_frame(uint64_t frame, const MenuTarget *t, const char **shot) {
    *shot = NULL;
    kbd_demo(frame, shot);
    if (!g_test.parsed) test_parse();
    if (g_test.next_set < g_test.n_sets && frame >= g_test.sets[g_test.next_set].frame) test_apply_sets(frame);
    if (g_perf_save.exchange(0)) cfg_save();
    perf_tick(plat_now_ns(), t);
    bool kbd = g_kbd.load() == 1;
    if (kbd) g_kbd_frames.fetch_add(1);
    if (kbd) g_search_kbd = false;   // the game's entry takes the keyboard over
    if (!kbd && !g_search_kbd && K.kbd_nav_was && g_ctx_ok) {   // the entry is gone (answered, or the caller gave up): ImGui's keyboard nav back
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        K.kbd_nav_was = false;
    }
    bool open = g_open.load(std::memory_order_relaxed) || kbd;
    if (!open) {
        if (g_save_pending) g_save_pending = opt_save_tick(1);   // closed: the last change goes to lumen.ini now
        if (g_test.at && !g_test.opened && frame >= g_test.at) {
            g_test.opened = frame;
            g_test.page = 0;
            g_tab_request = 0;
            set_open(1);
            open = true;
        } else if (!g_perf_mode && !fs_save_failed()) {
            return 0;
        }
    }
    if (g_failed_flag()) {
        set_open(0);
        return 0;
    }
    uint64_t t0 = plat_now_ns();
    if (!g_ctx_ok) make_context();
    float scale = menu_scale(t->height);
    if (!vk_up(t) || (g_font_scale != scale && !fonts_up(scale))) {
        rt_log("menu: Dear ImGui Vulkan back end set-up failed; the menu stays closed");
        g_failed.store(1);
        set_open(0);
        return 0;
    }
    if (g_style_scale != scale) {
        ImGui::GetStyle() = g_base_style;
        ImGui::GetStyle().ScaleAllSizes(scale);
        g_style_scale = scale;
    }
    list_gpus(t->instance);
    ImGuiIO &io = ImGui::GetIO();
    int reset = g_reset.exchange(0);
    if (reset) {
        io.ClearInputKeys();
        io.ClearInputMouse();
        g_last_ns = 0;
        g_focus_page = g_tab_request >= 0 ? g_tab_request : g_tab;   // opening: the first row has the cursor
        if (GImGui->OpenPopupStack.Size) ImGui::ClosePopupToLevel(0, false);   // a confirmation left open on closing
        g_modal = false;
        g_search[0] = 0;   // the menu opens on its tabs
        ImGui::ClearActiveID();   // a field left active: ImGui would write its old text back into the cleared query
        GImGui->InputTextDeactivatedState.ID = 0;
        g_search_active = g_search_kbd = false;
    }
    io.DisplaySize = ImVec2((float)t->width, (float)t->height);
    double dt = g_last_ns ? (t0 - g_last_ns) / 1e9 : 1 / 60.0;
    io.DeltaTime = (float)(dt < 1e-4 ? 1e-4 : dt > 0.1 ? 0.1 : dt);
    g_last_ns = t0;
    if (!open) {   // the overlay alone: no input reaches ImGui
    } else if (g_test.page < 0) {
        drain_events(io);
        pad_events(io, reset);
    } else {   // the test hook's pages: the user's input in a background test window must not change settings
        plat_mutex_lock(&ev_lock);
        ev_n = 0;
        plat_mutex_unlock(&ev_lock);
    }
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    if (kbd) {
        if (int r = layout_kbd(t->width, t->height, scale)) {
            int one = 1;
            g_kbd.compare_exchange_strong(one, r > 0 ? 2 : 3);   // (not over a timeout that already took it back)
        }
    } else if (open && g_search_kbd) {
        if (int r = layout_kbd(t->width, t->height, scale)) search_kbd_done(r);
    } else if (open) {
        layout_menu(t->width, t->height, scale);
    }
    perf_draw(t, scale);
    save_warning_draw(t, scale);
    ImGui::Render();
    if (open) g_save_pending = opt_save_tick(0);
    g_cost_ns += plat_now_ns() - t0;
    if (g_test.page >= 0 && frame >= g_test.opened + g_test.per_page * (uint64_t)(g_test.page + 1)) {
        static char path[512];   // this frame's image goes to a file; then the next tab, or the menu closes
        const char *dir = cfg_get("TOTK_MENU_TEST_DIR");
        snprintf(path, sizeof path, "%s/menu-test-%llu-%d.png", dir ? dir : ".", (unsigned long long)frame, g_test.page);
        *shot = path;
        if (++g_test.page == TAB_COUNT) {
            g_test.page = -1;
            set_open(0);   // the next frame lays out nothing
        } else {
            g_tab_request = g_test.page;
        }
    }
    return ImGui::GetDrawData()->TotalVtxCount > 0;
}

extern "C" void menu_overlay_draw(VkCommandBuffer cb) {
    uint64_t t0 = plat_now_ns();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cb);
    g_cost_ns += plat_now_ns() - t0;
    if (++g_cost_frames == 600) {
        rt_log("menu: %.3f ms CPU per open frame (layout and recording, mean of 600)", g_cost_ns / 600 / 1e6);
        g_cost_ns = g_cost_frames = 0;
    }
}
