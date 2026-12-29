// DLSS Frame Generation through NVIDIA Streamline: see vk_slfg.h.
//
// Ported from KarPur's runtime/vk_slfg.cpp (https://github.com/Grunttanamo/KarPur, MIT, Copyright (c) 2026 KarPur
// contributors), its interposer mode only: Streamline's manual hooking crashed there (in sl.common and in the driver) and
// is left out. What differs from KarPur: the inputs come from vk_fg_inputs.c (the camera is already split into projection,
// view, near, far and the reprojection matrices; the formats and usages are the images' own) and the frame carries
// extents (the scene's rw x rh in depth and motion vectors; the HUD-less picture at the window's size).
#ifdef _WIN32
#include "vk_slfg.h"

#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "third_party/streamline/sl.h"
#include "third_party/streamline/sl_dlss_g.h"
#include "third_party/streamline/sl_reflex.h"
#include "third_party/streamline/sl_pcl.h"
#include "third_party/streamline/sl_helpers_vk.h"

extern "C" {
#include "cfg.h"
#include "host.h"
}

namespace {
struct {
    int tried, active, wanted;
    HMODULE mod;
    PFun_slInit *init;
    PFun_slShutdown *shutdown;
    PFun_slIsFeatureSupported *supported;
    PFun_slGetFeatureFunction *feature_fn;
    PFun_slGetNewFrameToken *frame_token;
    PFun_slSetTagForFrame *tag;
    PFun_slSetConstants *constants;
    PFun_slGetFeatureRequirements *reqs;
    PFun_slGetFeatureVersion *version;
    PFun_slSetFeatureLoaded *load;
    PFun_slFreeResources *free_res;
    int unload;              // DLSS-G's plugin is unloaded while it is off (TOTK_FRAMEGEN_UNLOAD)
    // DLSS-G's entry points, asked again after every load: the headers' inline wrappers keep the first ones for good
    PFun_slDLSSGSetOptions *set_options;
    PFun_slDLSSGGetState *get_state;
} S;

void log_cb(sl::LogType type, const char *msg) {
    size_t n = strlen(msg);
    while (n && (msg[n - 1] == '\n' || msg[n - 1] == '\r')) n--;
    rt_log("framegen: streamline %s: %.*s", type == sl::LogType::eError ? "error" : type == sl::LogType::eWarn ? "warning" : "info",
           (int)n, msg);
}

const char *result_name(sl::Result r) {
    switch (r) {
    case sl::Result::eOk: return "ok";
    case sl::Result::eErrorAdapterNotSupported: return "adapter not supported";
    case sl::Result::eErrorOSOutOfDate: return "OS out of date";
    case sl::Result::eErrorDriverOutOfDate: return "driver out of date";
    case sl::Result::eErrorNoSupportedAdapterFound: return "no supported adapter";
    case sl::Result::eErrorFeatureMissing: return "feature missing (its DLLs?)";
    case sl::Result::eErrorFeatureNotSupported: return "feature not supported";
    case sl::Result::eErrorOSDisabledHWS: return "hardware-accelerated GPU scheduling off in Windows";
    default: return "error";
    }
}
}   // namespace

// ---- the SL_API functions, forwarded to the loaded interposer (the headers' inline helpers call these)
extern "C" {
sl::Result slGetFeatureFunction(sl::Feature feature, const char *name, void *&fn) {
    return S.feature_fn ? S.feature_fn(feature, name, fn) : sl::Result::eErrorNotInitialized;
}
}

// Read again after every settings change: the menu turns frame generation on and off while the game runs.
extern "C" int slfg_requested(void) {
    // one word, so the replay and the present thread cannot pair one version with another's value:
    // (cfg_version() + 1) << 8 | value; 0: never read
    static uint64_t cache;
    uint64_t v = (uint64_t)cfg_version() + 1, c = __atomic_load_n(&cache, __ATOMIC_ACQUIRE);
    if (c >> 8 != v) {
        const char *e = cfg_get("TOTK_FRAMEGEN");
        int n = e && *e ? atoi(e) : 0;
        c = v << 8 | (uint64_t)(n < 0 ? 0 : n > 4 ? 4 : n);
        __atomic_store_n(&cache, c, __ATOMIC_RELEASE);
    }
    return (int)(c & 0xff);
}
extern "C" int slfg_active(void) { return S.active; }
extern "C" int slfg_wanted_at_start(void) { return S.wanted; }

// The exe's imports from vulkan-1.dll pointed at sl.interposer.dll's functions of the same name (it exports the whole API;
// what it does not intercept it forwards to vulkan-1.dll). Returns the number of imports redirected.
static int patch_imports(HMODULE interposer) {
    uint8_t *base = (uint8_t *)GetModuleHandleW(NULL);
    auto dos = (IMAGE_DOS_HEADER *)base;
    auto nt = (IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return 0;
    int n = 0, missing = 0;
    for (auto d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++) {
        if (_stricmp((const char *)(base + d->Name), "vulkan-1.dll")) continue;
        auto names = (IMAGE_THUNK_DATA64 *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        auto iat = (IMAGE_THUNK_DATA64 *)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            const char *fn = (const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name;
            FARPROC p = GetProcAddress(interposer, fn);
            if (!p) { missing++; continue; }
            DWORD old;
            if (!VirtualProtect(&iat->u1.Function, sizeof iat->u1.Function, PAGE_READWRITE, &old)) continue;
            iat->u1.Function = (ULONGLONG)(uintptr_t)p;
            VirtualProtect(&iat->u1.Function, sizeof iat->u1.Function, old, &old);
            n++;
        }
    }
    rt_log("framegen: %d vulkan-1.dll imports now go through sl.interposer.dll (%d it does not export stay)", n, missing);
    return n;
}


// TOTK_FRAMEGEN_ASSUME_FOCUS=1 (test runs): DLSS-G generates nothing while its window is not the foreground one
// ("DLSS-G disabled: window not focused"), and a test copy on the second monitor must not take the focus from the player.
// sl.common.dll's and sl.pcl.dll's GetForegroundWindow import then answers with this process's own window.
static HWND own_window(void) {
    struct E { DWORD pid; HWND w; } e = {GetCurrentProcessId(), NULL};
    EnumWindows([](HWND h, LPARAM l) -> BOOL {
        E *e = (E *)l;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == e->pid && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) { e->w = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&e);
    return e.w;
}
static HWND WINAPI fake_foreground(void) {
    static HWND w;
    if (!w || !IsWindow(w)) w = own_window();
    return w ? w : GetForegroundWindow();
}
static void assume_focus(const wchar_t *dll) {
    HMODULE m = GetModuleHandleW(dll);
    if (!m) return;
    uint8_t *base = (uint8_t *)m;
    auto nt = (IMAGE_NT_HEADERS64 *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return;
    FARPROC real = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetForegroundWindow");
    int n = 0;
    for (auto d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++) {
        auto iat = (IMAGE_THUNK_DATA64 *)(base + d->FirstThunk);
        for (; iat->u1.Function; iat++)
            if ((FARPROC)(uintptr_t)iat->u1.Function == real) {
                DWORD old;
                if (VirtualProtect(&iat->u1.Function, sizeof iat->u1.Function, PAGE_READWRITE, &old)) {
                    iat->u1.Function = (ULONGLONG)(uintptr_t)fake_foreground;
                    VirtualProtect(&iat->u1.Function, sizeof iat->u1.Function, old, &old);
                    n++;
                }
            }
    }
    rt_log("framegen: GetForegroundWindow of %ls answers with the game window (%d imports; TOTK_FRAMEGEN_ASSUME_FOCUS, a test)", dll, n);
}

extern "C" void slfg_start(void) {
    if (S.tried) return;
    S.tried = 1;
    // TOTK_FRAMEGEN_PRELOAD: Streamline is loaded with frame generation off too, so the menu can turn it on later
    if (!slfg_requested() && !cfg_bool("TOTK_FRAMEGEN_PRELOAD")) return;
    S.wanted = 1;
    wchar_t dir[MAX_PATH], path[MAX_PATH + 32];
    DWORD len = GetModuleFileNameW(NULL, dir, MAX_PATH);
    while (len && dir[len - 1] != L'\\') len--;
    dir[len] = 0;
    static const wchar_t *const need[] = {L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss_g.dll", L"sl.reflex.dll",
                                          L"sl.pcl.dll", L"nvngx_dlssg.dll"};
    for (const wchar_t *n : need) {
        swprintf(path, MAX_PATH + 32, L"%ls%ls", dir, n);
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
            rt_log("framegen: %ls is not next to the exe: frame generation off", n);
            return;
        }
    }
    // OBS Studio's game capture layers (VK_LAYER_OBS_HOOK, VK_LAYER_WEOBS_HOOK, implicit) faulted in the driver when DLSS-G
    // cloned the swapchain's images (KarPur, 2026-11-08). Their own switch turns them off for this process only; OBS's
    // window or display capture still works. TOTK_FRAMEGEN_OBS=1 keeps them.
    if (!rt_knob("FRAMEGEN_OBS", "0")) {
        SetEnvironmentVariableA("DISABLE_VULKAN_OBS_CAPTURE", "1");
        _putenv("DISABLE_VULKAN_OBS_CAPTURE=1");
        rt_log("framegen: OBS's Vulkan capture layers off for this process (they break DLSS-G's swapchain)");
    }
    swprintf(path, MAX_PATH + 32, L"%lssl.interposer.dll", dir);
    S.mod = LoadLibraryW(path);
    if (!S.mod) { rt_log("framegen: cannot load sl.interposer.dll (error %lu): off", GetLastError()); return; }
#define FN(f, name) S.f = (decltype(S.f))(void *)GetProcAddress(S.mod, name)
    FN(init, "slInit");
    FN(shutdown, "slShutdown");
    FN(supported, "slIsFeatureSupported");
    FN(feature_fn, "slGetFeatureFunction");
    FN(frame_token, "slGetNewFrameToken");
    FN(tag, "slSetTagForFrame");
    FN(constants, "slSetConstants");
    FN(reqs, "slGetFeatureRequirements");
    FN(version, "slGetFeatureVersion");
    FN(load, "slSetFeatureLoaded");
    FN(free_res, "slFreeResources");
#undef FN
    if (!S.init || !S.shutdown || !S.supported || !S.feature_fn || !S.frame_token || !S.tag || !S.constants) {
        rt_log("framegen: sl.interposer.dll lacks entry points: off");
        return;
    }
    static const sl::Feature features[] = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
    static const wchar_t *paths[1];
    static wchar_t plugin_dir[MAX_PATH];
    wcscpy(plugin_dir, dir);
    paths[0] = plugin_dir;
    sl::Preferences p{};
    p.showConsole = false;
    p.logLevel = rt_knob("FRAMEGEN_VERBOSE", "0") ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
    p.pathsToPlugins = paths;
    p.numPathsToPlugins = 1;
    // NGX needs a writable data folder (KarPur: without one its feature query failed and Streamline dropped DLSS-G)
    p.pathToLogsAndData = plugin_dir;
    p.logMessageCallback = log_cb;
    // frame-based tagging; no over-the-air downloads; no debug text
    p.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseFrameBasedResourceTagging |
              sl::PreferenceFlags::eDisableDebugText;
    p.featuresToLoad = features;
    p.numFeaturesToLoad = 3;
    p.applicationId = 231313132;   // the id NVIDIA's samples use for builds without an NVIDIA-issued one (as vk_dlaa.c)
    p.engine = sl::EngineType::eCustom;
    p.engineVersion = "Lumen Recast";
    p.renderAPI = sl::RenderAPI::eVulkan;
    sl::Result r = S.init(p, sl::kSDKVersion);
    if (r != sl::Result::eOk) {
        rt_log("framegen: slInit failed (%d, %s): off", (int)r, result_name(r));
        return;
    }
    if (!patch_imports(S.mod)) {
        rt_log("framegen: no vulkan-1.dll imports to redirect: off");
        S.shutdown();
        return;
    }
    if (rt_knob("FRAMEGEN_ASSUME_FOCUS", "0")) assume_focus(L"sl.common.dll"), assume_focus(L"sl.pcl.dll");
    S.active = 1;
    rt_log("framegen: Streamline initialised (SDK %d.%d.%d headers) as the Vulkan loader; TOTK_FRAMEGEN=%d", SL_VERSION_MAJOR,
           SL_VERSION_MINOR, SL_VERSION_PATCH, slfg_requested());
}

static struct {
    int mult;                            // presented frames per rendered one (2..4); below 2: frame generation off
    int marking;                         // frames get Reflex's markers (from the first switch on until a switch off)
    int reset;                           // the next tagged frame starts DLSS-G's history anew (after a switch)
    int options_set, logged, errors, warned_cam;
    int used;                            // DLSS-G's mode was on since it was last freed
    int refused;                         // the multiplier whose plugin load failed: not tried again until it changes
    int on;                              // DLSS-G's mode is on (off while frames come without inputs)
    uint64_t paused;                     // times it was paused
    // what DLSS-G reports (slDLSSGGetState, each present): the frames it put on screen, against the rendered ones
    uint64_t shown, rendered, t0;
    uint64_t log_shown, log_rendered, log_t0, status_or;
    uint64_t log_paused;                 // paused since the last framegen: line
    volatile float shown_fps;
    sl::FrameToken *token;               // the frame being presented (slfg_frame -> slfg_present_mark)
    uint32_t index;
    uint32_t ow, oh, rw, rh;
} F;

extern "C" void slfg_device_ready(VkPhysicalDevice phys) {
    if (!S.active) return;
    sl::AdapterInfo ai{};
    ai.vkPhysicalDevice = phys;
    sl::Result r = S.supported(sl::kFeatureDLSS_G, ai), rr = S.supported(sl::kFeatureReflex, ai);
    sl::FeatureRequirements req{};
    if (S.reqs) S.reqs(sl::kFeatureDLSS_G, req);
    sl::FeatureVersion ver{};
    if (S.version) S.version(sl::kFeatureDLSS_G, ver);
    rt_log("framegen: DLSS-G %s (%s), Reflex %s; DLSS-G %u.%u.%u, NGX %u.%u.%u; needs V-Sync off %s, hardware scheduling %s; "
           "driver %u.%u needed, %u.%u here",
           r == sl::Result::eOk ? "supported" : "NOT supported", result_name(r), rr == sl::Result::eOk ? "supported" : "not supported",
           ver.versionSL.major, ver.versionSL.minor, ver.versionSL.build, ver.versionNGX.major, ver.versionNGX.minor, ver.versionNGX.build,
           (req.flags & sl::FeatureRequirementFlags::eVSyncOffRequired) ? "yes" : "no",
           (req.flags & sl::FeatureRequirementFlags::eHardwareSchedulingRequired) ? "required" : "not required",
           req.driverVersionRequired.major, req.driverVersionRequired.minor, req.driverVersionDetected.major,
           req.driverVersionDetected.minor);
    // Before the first swapchain: the device above was made with what DLSS-G needs; while it is off its plugin is
    // unloaded, so there is no proxy swapchain, extra present queue work or copy (Streamline's DLSS-G guide, 18.0).
    S.unload = S.load && rt_knob("FRAMEGEN_UNLOAD", "1");
    F.mult = slfg_requested();
    if (S.unload && F.mult < 2) {
        sl::Result u = S.load(sl::kFeatureDLSS_G, false);
        if (u != sl::Result::eOk) {
            rt_log("framegen: unloading DLSS-G failed (%d, %s): it stays loaded while off", (int)u, result_name(u));
            S.unload = 0;
        } else
            rt_log("framegen: DLSS-G unloaded until it is turned on (F1 > Screen)");
    }
}

extern "C" void slfg_shutdown(void) {
    if (!S.active) return;   // (the imports stay redirected; the process is ending)
    S.shutdown();
    S.active = 0;
    rt_log("framegen: Streamline shut down");
}

// ---- frame generation
static void copy_rows(sl::float4x4 &d, const float *m) {   // a column-major array read as rows: Streamline's row-major
    for (int r = 0; r < 4; r++) d.row[r] = sl::float4(m[4 * r], m[4 * r + 1], m[4 * r + 2], m[4 * r + 3]);
}

static int inv4c(const float *m, float *o) {   // the 4x4 inverse by cofactors (the same layout in and out)
    float a[16];
    a[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    a[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    a[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    a[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    a[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    a[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    a[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    a[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    a[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    a[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    a[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    a[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    a[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    a[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    a[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    a[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * a[0] + m[1] * a[4] + m[2] * a[8] + m[3] * a[12];
    if (fabsf(det) < 1e-30f) return 0;
    for (int i = 0; i < 16; i++) o[i] = a[i] / det;
    return 1;
}

static sl::Resource image_res(VkImage img, VkImageView view, VkFormat fmt, uint32_t usage, uint32_t w, uint32_t h) {
    sl::Resource r(sl::ResourceType::eTex2d, (void *)img, nullptr, (void *)view, (uint32_t)VK_IMAGE_LAYOUT_GENERAL);
    r.width = w, r.height = h, r.nativeFormat = (uint32_t)fmt, r.mipLevels = 1, r.arrayLayers = 1, r.usage = usage;
    r.flags = 0;
    return r;
}

static void fg_fail(const char *what, sl::Result r) {
    if (F.errors++ < 8) rt_log("framegen: %s failed (%d, %s)", what, (int)r, result_name(r));
}

static sl::Result dlssg_set_options(const sl::ViewportHandle &vp, const sl::DLSSGOptions &o) {
    if (!S.set_options) {
        sl::Result r = slGetFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", (void *&)S.set_options);
        if (r != sl::Result::eOk) return r;
    }
    return S.set_options(vp, o);
}

static sl::Result dlssg_get_state(const sl::ViewportHandle &vp, sl::DLSSGState &st) {
    if (!S.get_state) {
        sl::Result r = slGetFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGGetState", (void *&)S.get_state);
        if (r != sl::Result::eOk) return r;
    }
    return S.get_state(vp, st, nullptr);
}

// TOTK_FRAMEGEN_KEEP (default 1; 0 turns it off): DLSS-G keeps its resources while it is off, so turning it back on does not load it again.
static void keep_resources(sl::DLSSGOptions &o) {
    const char *e = cfg_get("TOTK_FRAMEGEN_KEEP");
    if (!e || *e != '0') o.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
}

static void markers_no_inputs(sl::ViewportHandle vp) {
    uint32_t idx = ++F.index;
    sl::Result r = S.frame_token(F.token, &idx);
    if (r != sl::Result::eOk || !F.token) { fg_fail("slGetNewFrameToken", r); F.token = nullptr; return; }
    slPCLSetMarker(sl::PCLMarker::eSimulationStart, *F.token);
    slPCLSetMarker(sl::PCLMarker::eSimulationEnd, *F.token);
    slPCLSetMarker(sl::PCLMarker::eRenderSubmitStart, *F.token);
    slPCLSetMarker(sl::PCLMarker::eRenderSubmitEnd, *F.token);
    if (F.on) {
        sl::DLSSGOptions o{};
        o.mode = sl::DLSSGMode::eOff;
        keep_resources(o);
        r = dlssg_set_options(vp, o);
        if (r != sl::Result::eOk) {   // still on: the next frame without inputs tries again
            fg_fail("slDLSSGSetOptions (off)", r);
            F.options_set = 0;
            return;
        }
        F.on = 0, F.options_set = 0;
        F.log_paused++;
        if (F.paused++ < 4) rt_log("framegen: paused for a frame without inputs");
    }
}

// TOTK_FRAMEGEN_TEST="<present>:<value>,..." (test runs, ascending): sets framegen at those presents, as the menu does
static void test_schedule(void) {
    static const char *next;
    static int init;
    static uint64_t presents;
    if (!init) init = 1, next = cfg_get("TOTK_FRAMEGEN_TEST");
    presents++;
    while (next && *next) {
        char *end;
        unsigned long long at = strtoull(next, &end, 10);
        if (*end != ':') { next = nullptr; break; }
        if (presents < at) break;
        const char *v = end + 1;
        long n = strtol(v, &end, 10);
        char value[8];
        snprintf(value, sizeof value, "%ld", n < 0 ? 0 : n > 4 ? 4 : n);
        rt_log("framegen: test: framegen = %s at present %llu", value, (unsigned long long)presents);
        cfg_set("TOTK_FRAMEGEN", value);
        next = *end == ',' ? end + 1 : nullptr;
    }
}

// The setting changed between off (below 2) and on, or the multiplier did: 1 when the switch needs the swapchain gone
// (slfg_switch, then a new one), 2 when it only needs the device idle (the plugin stays loaded), else the change is taken
// here and by the next frame.
extern "C" int slfg_switch_pending(void) {
    if (!S.active) return 0;
    test_schedule();
    int want = slfg_requested();
    if (want != F.refused) F.refused = 0;
    if (F.refused || want == F.mult || (want < 2 && F.mult < 2)) return 0;
    if ((want >= 2) != (F.mult >= 2)) return S.unload ? 1 : 2;
    slfg_switch();
    return 0;
}

// The present thread, between frames, the device idle when it turns on or off; with S.unload no swapchain exists then. Nothing of the other state is
// kept: DLSS-G's resources are freed on the way off, and on the way on options, counters and history start anew.
extern "C" void slfg_switch(void) {
    int want = slfg_requested(), was_on = F.mult >= 2, on = want >= 2;
    sl::ViewportHandle vp(0);
    sl::Result r;
    if (was_on != on) F.errors = 0;   // a switch's own failures are always logged
    if (was_on && !on) {
        if (F.used) {   // also after a pause, which kept the resources: off without eRetainResourcesWhenOff
            sl::DLSSGOptions o{};
            o.mode = sl::DLSSGMode::eOff;
            r = dlssg_set_options(vp, o);
            if (r != sl::Result::eOk) fg_fail("slDLSSGSetOptions (off)", r);
        }
        if (S.free_res && F.used) {
            r = S.free_res(sl::kFeatureDLSS_G, vp);
            if (r != sl::Result::eOk) fg_fail("slFreeResources", r);
        }
        if (F.marking) {
            sl::ReflexOptions ro{};
            ro.mode = sl::ReflexMode::eOff;
            r = slReflexSetOptions(ro);
            if (r != sl::Result::eOk) fg_fail("slReflexSetOptions (off)", r);
        }
    }
    if (S.unload && was_on != on) {
        r = S.load(sl::kFeatureDLSS_G, on);
        S.set_options = nullptr, S.get_state = nullptr;
        if (r != sl::Result::eOk) {
            fg_fail("slSetFeatureLoaded", r);
            if (on) {
                F.refused = want;
                rt_log("framegen: frame generation stays off; set it off and on again to retry");
                return;
            }
        }
    }
    F.mult = want;
    F.options_set = 0;
    if (was_on != on) {
        F.on = F.marking = F.logged = F.used = 0;
        F.reset = 1;
        F.token = nullptr;
        F.shown = F.rendered = F.t0 = 0;
        F.log_shown = F.log_rendered = F.log_t0 = F.status_or = F.log_paused = 0;
        F.paused = 0;
        F.shown_fps = 0.0f;
    }
    rt_log("framegen: switched to framegen = %d while running", want);
}

extern "C" void slfg_frame(VkCommandBuffer cb, const SlfgFrame *f) {
    if (!S.active || F.mult < 2) return;   // off, or Streamline only
    F.marking = 1;
    sl::ViewportHandle vp(0);
    // Every present needs its frame's Reflex markers, or DLSS-G stops (KarPur: eDLSSGStatusFailReflexNotDetectedAtRuntime)
    if (!f) { markers_no_inputs(vp); return; }
    if (!F.options_set || F.ow != f->ow || F.oh != f->oh || F.rw != f->rw || F.rh != f->rh) {
        sl::ReflexOptions ro{};
        ro.mode = sl::ReflexMode::eLowLatency;
        sl::Result r = slReflexSetOptions(ro);
        if (r != sl::Result::eOk) fg_fail("slReflexSetOptions", r);
        sl::DLSSGOptions o{};
        o.mode = sl::DLSSGMode::eOn;
        keep_resources(o);
        o.numFramesToGenerate = (uint32_t)(F.mult - 1);
        o.mvecDepthWidth = f->rw, o.mvecDepthHeight = f->rh, o.colorWidth = f->ow, o.colorHeight = f->oh;
        r = dlssg_set_options(vp, o);
        if (r != sl::Result::eOk) {   // not confirmed: ask again with the next frame's inputs
            fg_fail("slDLSSGSetOptions", r);
            F.options_set = 0;
            markers_no_inputs(vp);
            return;
        }
        rt_log("framegen: DLSS-G on, %d presented frames per rendered one; inputs %ux%u, picture %ux%u", F.mult,
                    f->rw, f->rh, f->ow, f->oh);
        F.options_set = 1, F.on = F.used = 1, F.ow = f->ow, F.oh = f->oh, F.rw = f->rw, F.rh = f->rh;
    }
    uint32_t idx = ++F.index;
    sl::Result r = S.frame_token(F.token, &idx);
    if (r != sl::Result::eOk || !F.token) { fg_fail("slGetNewFrameToken", r); F.token = nullptr; return; }
    // Reflex markers: the game's simulation and render submission of this frame are over by now (the present thread sees
    // the frame only when it is done); marked here, in order, so PCL and DLSS-G see a whole frame
    slPCLSetMarker(sl::PCLMarker::eSimulationStart, *F.token);
    slPCLSetMarker(sl::PCLMarker::eSimulationEnd, *F.token);
    slPCLSetMarker(sl::PCLMarker::eRenderSubmitStart, *F.token);
    // the tags: copies, in this command buffer (the game's next frame overwrites the originals, which these are not)
    sl::Resource depth = image_res(f->depth, f->depth_view, f->depth_format, f->depth_usage, f->rw, f->rh);
    sl::Resource mv = image_res(f->mv, f->mv_view, f->mv_format, f->mv_usage, f->rw, f->rh);
    sl::Resource hl = image_res(f->hudless, f->hudless_view, f->hudless_format, f->hudless_usage, f->ow, f->oh);
    sl::Extent er{0, 0, f->rw, f->rh}, eo{0, 0, f->ow, f->oh};
    sl::ResourceTag tags[3] = {sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &er),
                               sl::ResourceTag(&mv, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &er),
                               sl::ResourceTag(&hl, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eOnlyValidNow, &eo)};
    r = S.tag(*F.token, vp, tags, 3, (sl::CommandBuffer *)cb);
    if (r != sl::Result::eOk) fg_fail("slSetTagForFrame", r);
    // the camera
    sl::Constants k{};
    float inv_proj[16];
    copy_rows(k.cameraViewToClip, f->proj);
    if (inv4c(f->proj, inv_proj)) copy_rows(k.clipToCameraView, inv_proj);
    copy_rows(k.clipToPrevClip, f->clip_to_prev);
    copy_rows(k.prevClipToClip, f->prev_to_clip);
    static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    copy_rows(k.clipToLensClip, ident);
    k.jitterOffset = sl::float2(f->jx, f->jy);
    k.mvecScale = sl::float2(f->mv_scale[0], f->mv_scale[1]);
    k.cameraPinholeOffset = sl::float2(0, 0);
    k.cameraPos = sl::float3(f->pos[0], f->pos[1], f->pos[2]);
    k.cameraRight = sl::float3(f->right[0], f->right[1], f->right[2]);
    k.cameraUp = sl::float3(f->up[0], f->up[1], f->up[2]);
    k.cameraFwd = sl::float3(f->fwd[0], f->fwd[1], f->fwd[2]);
    k.cameraNear = f->near_z;
    k.cameraFar = f->far_z;
    k.cameraFOV = f->fov_y;
    k.cameraAspectRatio = f->aspect;
    k.depthInverted = f->depth_inv ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    k.cameraMotionIncluded = sl::Boolean::eTrue;
    k.motionVectors3D = sl::Boolean::eFalse;
    k.reset = f->reset || F.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    k.orthographicProjection = sl::Boolean::eFalse;
    k.motionVectorsDilated = sl::Boolean::eFalse;
    k.motionVectorsJittered = sl::Boolean::eFalse;
    r = S.constants(k, *F.token, vp);
    if (r != sl::Result::eOk) fg_fail("slSetConstants", r);
    else F.reset = 0;   // else the next frame asks for the history reset again
    slPCLSetMarker(sl::PCLMarker::eRenderSubmitEnd, *F.token);
    if (!F.logged++)
        rt_log("framegen: first frame tagged: depth and motion vectors %ux%u, HUD-less picture %ux%u (format %d); near %.3f far %.1f, "
               "fov %.1f deg, jitter %.3f %.3f, mv scale %g %g, depth %s",
               f->rw, f->rh, f->ow, f->oh, (int)f->hudless_format, k.cameraNear, k.cameraFar, k.cameraFOV * 57.29578f, f->jx, f->jy,
               f->mv_scale[0], f->mv_scale[1], f->depth_inv ? "reversed" : "forward");
}

// After each present: how many frames DLSS-G showed since the last call, summed into the overlay's number (~1 s) and a
// log line (~10 s)
static void count_shown(void) {
    sl::DLSSGState st{};
    sl::Result r = dlssg_get_state(sl::ViewportHandle(0), st);
    if (r != sl::Result::eOk) return;
    uint64_t now = GetTickCount64();
    if (!F.t0) F.t0 = F.log_t0 = now;
    F.shown += st.numFramesActuallyPresented, F.rendered++;
    F.log_shown += st.numFramesActuallyPresented, F.log_rendered++;
    F.status_or |= (uint64_t)st.status;
    if (now - F.t0 >= 1000) {
        F.shown_fps = (float)((double)F.shown * 1000.0 / (double)(now - F.t0));
        F.shown = F.rendered = 0, F.t0 = now;
    }
    if (now - F.log_t0 >= 10000) {
        double s = (double)(now - F.log_t0) / 1000.0;
        rt_log("framegen: %.1f frames shown per second for %.1f rendered (%.2f each), DLSS-G %s, status %#llx, paused %llu times", F.log_shown / s,
               F.log_rendered / s, F.log_rendered ? (double)F.log_shown / (double)F.log_rendered : 0.0, F.on ? "on" : "paused",
               (unsigned long long)F.status_or, (unsigned long long)F.log_paused);
        F.log_shown = F.log_rendered = F.status_or = F.log_paused = 0, F.log_t0 = now;
    }
}

extern "C" float slfg_shown_fps(void) { return S.active && F.mult >= 2 ? F.shown_fps : 0.0f; }

extern "C" void slfg_present_mark(int end) {
    if (!S.active || F.mult < 2 || !F.token) return;
    slPCLSetMarker(end ? sl::PCLMarker::ePresentEnd : sl::PCLMarker::ePresentStart, *F.token);
    if (end) F.token = nullptr, count_shown();
}

#else   // Streamline is Windows-only
#include "vk_slfg.h"
extern "C" int slfg_requested(void) { return 0; }
extern "C" int slfg_active(void) { return 0; }
extern "C" int slfg_wanted_at_start(void) { return 0; }
extern "C" void slfg_start(void) {}
extern "C" void slfg_device_ready(VkPhysicalDevice phys) { (void)phys; }
extern "C" void slfg_shutdown(void) {}
extern "C" int slfg_switch_pending(void) { return 0; }
extern "C" void slfg_switch(void) {}
extern "C" void slfg_frame(VkCommandBuffer cb, const SlfgFrame *f) { (void)cb, (void)f; }
extern "C" void slfg_present_mark(int end) { (void)end; }
extern "C" float slfg_shown_fps(void) { return 0.0f; }
#endif
