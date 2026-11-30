// SPDX-License-Identifier: GPL-2.0-or-later
// flat2vr harness: see gr2_vr.h. Stage 1: the game's finished frame on a quad floating in front of the player.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <thread>
#include <vector>

#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vr/gr2_vr.h"
#include "video_core/renderer_vulkan/vr/vr_multiview.h"

#define XR_USE_GRAPHICS_API_VULKAN
#include "../../../../third_party/openxr/include/openxr/openxr.h"
#include "../../../../third_party/openxr/include/openxr/openxr_platform.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace Vulkan::Vr {
#ifdef _WIN32
bool InstallWiderFov(float k); // defined below (needs the guest image address)
void FovLockFrame(bool scene); // defined below: keeps the rendered FOV constant (GR2_VR_FOV_LOCK)
void HeadCamPublish();         // defined below: the head camera's transform for the game's next camera copy
bool InstallHeadCamera();      // defined below (needs the guest image address)
#endif
// Head camera (GR2_VR_CAMERA=head, json "camera_mode": "head"): the head turns the rendered view directly (orbiting around
// the game's own camera target = Kat) and the right stick stays the player's. False until the code patch is installed;
// any failure leaves the head -> right stick loop (camera_mode "stick").
std::atomic<bool> g_head_mode{false};
bool HeadMode() {
    return g_head_mode.load(std::memory_order_relaxed);
}
namespace {

#define VK_FN VULKAN_HPP_DEFAULT_DISPATCHER

void Log(const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("VR: %s\n", text);
    std::fflush(stdout);
}

// Log levels (2026-11-30). Basic (default): start-up and configuration, warnings and errors, recentres, mode switches
// (levitation), the watchdog, freeze and crash reports - what the usual problems (start-up, crash) need, and almost no writes
// while playing. Debug (GR2_VR_LOG=1): also the periodic telemetry (pose, follow, head camera, headset rate, zoom and FOV
// factor changes) and the port's own frame statistics (TlgStats::enabled). Every line is flushed: on a USB drive a steady
// stream of them made the game choke.
bool Verbose() {
    static const bool on = [] {
        const char* e = std::getenv("GR2_VR_LOG");
        return e && e[0] == '1';
    }();
    return on;
}

// Developer hooks (pass log, skip list, constant / camera dumps, constant stick): only with GR2_VR_DEV=1. Their flag files
// live in GR2_VR_DEV_DIR (default C:\temp\harness). Empty string: off (never touches the disk).
std::string DevPath(const char* name) {
    static const std::string dir = [] {
        const char* on = std::getenv("GR2_VR_DEV");
        if (!on || on[0] != '1') {
            return std::string();
        }
        const char* d = std::getenv("GR2_VR_DEV_DIR");
        std::string out = d && d[0] ? d : "C:\\temp\\harness";
        if (out.back() != '\\' && out.back() != '/') {
            out += '\\';
        }
        return out;
    }();
    return dir.empty() ? std::string() : dir + name;
}

#define XR_FUNCTIONS                                                                                                   \
    XR_FN(CreateInstance)                                                                                              \
    XR_FN(DestroyInstance)                                                                                             \
    XR_FN(GetSystem)                                                                                                   \
    XR_FN(GetVulkanInstanceExtensionsKHR)                                                                              \
    XR_FN(GetVulkanDeviceExtensionsKHR)                                                                                \
    XR_FN(GetVulkanGraphicsDeviceKHR)                                                                                  \
    XR_FN(GetVulkanGraphicsRequirementsKHR)                                                                            \
    XR_FN(CreateSession)                                                                                               \
    XR_FN(BeginSession)                                                                                                \
    XR_FN(EndSession)                                                                                                  \
    XR_FN(PollEvent)                                                                                                   \
    XR_FN(CreateReferenceSpace)                                                                                        \
    XR_FN(EnumerateSwapchainFormats)                                                                                   \
    XR_FN(CreateSwapchain)                                                                                             \
    XR_FN(DestroySwapchain)                                                                                            \
    XR_FN(EnumerateSwapchainImages)                                                                                    \
    XR_FN(AcquireSwapchainImage)                                                                                       \
    XR_FN(WaitSwapchainImage)                                                                                          \
    XR_FN(ReleaseSwapchainImage)                                                                                       \
    XR_FN(WaitFrame)                                                                                                   \
    XR_FN(BeginFrame)                                                                                                  \
    XR_FN(EndFrame)                                                                                                    \
    XR_FN(LocateSpace)                                                                                                 \
    XR_FN(LocateViews)

struct Functions {
    PFN_xrGetInstanceProcAddr GetInstanceProcAddr{};
#define XR_FN(name) PFN_xr##name name{};
    XR_FUNCTIONS
#undef XR_FN
};

constexpr u32 kRing = 6; // screen images the presenter fills in turn

// A head pose in LOCAL space (OpenXR: x right, y up, -z forward) and the frustum a frame was rendered with.
struct Pose {
    float q[4]{0, 0, 0, 1}; // x y z w
    float p[3]{0, 0, 0};
};

// The presenter's ring of screen images at one frame size. Replaced (not destroyed in place) when the size changes: the
// headset thread frees an old set once nothing refers to it and the GPU work that used it is done.
struct ScreenSet {
    std::array<VkImage, kRing> image{};
    std::array<VkDeviceMemory, kRing> memory{};
    u32 width = 0, height = 0;
    bool srgb = false, rgba = false;
    VkSemaphore semaphore{}; // the timeline of the last frame written into the set, and its tick
    u64 last_tick = 0;
};

// An OpenXR swapchain with its images (the UI quad's, or one eye's).
struct Chain {
    XrSwapchain handle{XR_NULL_HANDLE};
    std::vector<XrSwapchainImageVulkanKHR> images;
    u32 width = 0, height = 0;
    bool has_content = false;
};

struct Published {
    std::shared_ptr<ScreenSet> set; // the ring the image is in (keeps it alive)
    int eye = 0;           // which eye this 3D frame was rendered for (alternate-eye rendering)
    bool has_pose = false; // a 3D scene frame rendered from `pose`
    Pose pose;
    float tan_x = 1.f, tan_y = 1.f; // half angles' tangents of the rendered frustum
    u32 index = 0;
    u32 index_r = 0;      // multiview: the right eye's ring image (the left eye's is `index`)
    bool stereo = false;  // multiview: both eyes of this 3D frame are in the ring
    u32 width = 0, height = 0;
    VkSemaphore semaphore{};
    u64 tick = 0;
    u64 serial = 0;
    bool scene = false;
};

struct State {
    std::once_flag init_once;
    Functions xr;
    XrInstance instance{XR_NULL_HANDLE};
    XrSystemId system{XR_NULL_SYSTEM_ID};
    std::string instance_extension_text, device_extension_text;
    std::vector<const char*> instance_extensions, device_extensions;
    bool device_extensions_queried = false;

    VkDevice device{};
    VkPhysicalDevice physical_device{};
    VkQueue queue{};
    XrSession session{XR_NULL_HANDLE};
    XrSpace local_space{XR_NULL_HANDLE};
    XrSpace view_space{XR_NULL_HANDLE};
    XrSessionState session_state{XR_SESSION_STATE_UNKNOWN};
    bool running = false;
    u32 queue_index = 0;      // the headset's queue in the graphics family
    bool own_queue = false;   // true: separate from the game's (no submit mutex needed)
    VkFormat format = VK_FORMAT_UNDEFINED;

    Chain quad;                    // menus, movies, loading: the floating screen
    std::array<Chain, 2> eye_chain; // 3D scene frames: one swapchain per eye (alternate-eye rendering)
    struct EyeLayer {
        bool valid = false;
        Pose pose;
        float tan_x = 1.f, tan_y = 1.f;
    };
    std::array<EyeLayer, 2> eye_layer;
    bool stereo_mv = false;        // GR2_VR_STEREO=mv: native stereo (Vulkan multiview), both eyes every frame
    float ipd = 0.064f;            // metres (the runtime's, once located)
    bool zoom_auto = true;         // GR2_VR_ZOOM=auto: magnify until the picture covers the headset's whole field of view
    std::atomic<float> hs_min_x{0.f}, hs_min_y{0.f}; // the narrowest side per axis (nasal): what a symmetric layer always shows
    std::atomic<float> hs_tan_x{0.f}, hs_tan_y{0.f}; // the headset's per-eye half field of view (tangents, widest side)
    float follow_gain = 1.0f;      // GR2_VR_FOLLOW_GAIN: speed of the camera following the head
    std::atomic<u64> record_count{0};
    std::atomic<u64> dump_frames{0};
    float zoom_fill = 0.9f;        // GR2_VR_ZOOM_FILL: 0 = whole picture visible (bars), 1 = fills the view (edges cropped)
    float zoom = 1.0f;             // GR2_VR_ZOOM: layer frustum shrunk by this factor (magnifies, crops the edges)
    float world_scale = 1.0f;      // game units per metre (GR2_VR_SCALE) for the eye separation in the render

    // Screen ring (presenter writes, headset thread reads)
    std::shared_ptr<ScreenSet> screens; // the current ring (presenter thread)
    std::mutex graveyard_mutex;
    std::vector<std::shared_ptr<ScreenSet>> graveyard; // replaced rings, freed by the headset thread
    u32 screen_next = 0;
    Published pending;

    VkCommandPool pool{};
    std::array<VkCommandBuffer, 3> cmds{};
    std::array<VkFence, 3> fences{};
    u32 next_cmd = 0;

    std::mutex publish_mutex;
    std::condition_variable publish_cv;
    Published published;
    u64 shown_serial = 0;
    std::atomic<bool> scene_active{false};
    std::atomic<float> ui_fit{1.f}; // fraction of the picture the headset shows (min of both axes): the HUD must fit inside it

    // Head tracking
    std::mutex head_mutex;
    bool head_valid = false;
    Pose head;                    // latest, absolute in LOCAL
    Pose ref;                     // recentre reference: yaw-only orientation + position
    bool ref_set = false;
    bool recenter_pending = true; // first scene frame
    std::atomic<std::chrono::steady_clock::rep> recenter_at{0}; // a recentre requested for this time (0: none)
    // The game's camera follows the head through small right-stick deflections (GR2_VR_STICK=0 turns it off): the
    // camera orientation (columns = view rows) at the recentre, the head's movement since it, and the game's camera now.
    float cm0[9]{1, 0, 0, 0, 1, 0, 0, 0, 1}, cm_now[9]{1, 0, 0, 0, 1, 0, 0, 0, 1}, head_rel[9]{1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool cm0_valid = false, cm_now_valid = false;
    std::atomic<float> stick_x{0.f}, stick_y{0.f};
    std::atomic<float> user_x{0.f}, user_y{0.f};   // the player's own right stick (before the loop's addition)
    float user_yaw = 0.f, user_pitch = 0.f;        // degrees the player has turned the reference with the stick
    // Kat's up = the axis the game turns its camera about with the stick: world up on the ground, but after a gravity shift
    // the game rolls its camera with Kat (walls, ceilings, levitation). The loop used world up everywhere, so there the
    // stick's turn came out partly as pitch or reversed (user, 2026-11-24: "moving my head to the right is reversed" while
    // levitating). Estimated from the camera itself: the game never rolls its camera about Kat's up, so the camera's right
    // axis stays perpendicular to it (NoteCamera keeps up perpendicular to the right axis with the smallest change).
    float up[3]{0, 1, 0};
    bool up_valid = false;          // false: start again from world up (first scene frame, back from a menu)
    std::atomic<bool> levitating{false}; // the game's levitation camera (its own FOV under ~45 deg), set by the FOV lock
    std::chrono::steady_clock::time_point last_record = std::chrono::steady_clock::now();
    std::atomic<std::chrono::steady_clock::rep> stick_time{0};
    std::atomic<bool> was_scene{false}; // read by the headset thread too (head camera: identity outside 3D frames)
    std::chrono::steady_clock::time_point ui_since = std::chrono::steady_clock::now();
    Pose render_pose;             // what the camera patch used this frame
    float render_tan_x = 1.f, render_tan_y = 1.f;
    bool render_valid = false;
    Published layer;              // what the headset shows now
    bool scene_mode = false;      // headset thread: showing 3D eyes (else the quad)

    std::thread thread;
    // Hardening: what the headset thread is doing (the watchdog logs a stage that lasts over a second), and swapchains
    // retired by a size change whose destruction waits until the compositor can no longer be showing them.
    std::atomic<const char*> phase{"init"};
    std::atomic<std::chrono::steady_clock::rep> phase_since{0};
    struct DeadChain {
        XrSwapchain handle;
        u64 frame; // destroy once frames_ended passes this
    };
    std::vector<DeadChain> dead_chains;
    u64 total_ended = 0; // xrEndFrame calls since the start (never reset)
    std::atomic<bool> quit{false};
    u64 frames_shown = 0, frames_ended = 0;
    std::atomic<u64> dbg_calls{0}, dbg_not_running{0}, dbg_sig_fail{0}, dbg_no_head{0}, dbg_ok{0};
    std::chrono::steady_clock::time_point report_since = std::chrono::steady_clock::now();
};
State g;

bool Check(XrResult result, const char* what) {
    if (XR_FAILED(result)) {
        Log("%s failed (%d)", what, int(result));
        return false;
    }
    return true;
}

void SetPhase(const char* what) {
    g.phase.store(what);
    g.phase_since.store(std::chrono::steady_clock::now().time_since_epoch().count());
}

bool Finite3(const float* v, int n) {
    for (int i = 0; i < n; ++i) {
        if (!std::isfinite(v[i])) {
            return false;
        }
    }
    return true;
}

// Queue access (the OpenXR runtime uses the game's queue too) is serialized with the renderer's submissions.
struct QueueLock {
    std::unique_lock<std::mutex> lock;
    QueueLock() {
        if (!g.own_queue) {
            lock = std::unique_lock<std::mutex>{Scheduler::submit_mutex};
        }
    }
};

bool LoadLoader() {
#ifdef _WIN32
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    HMODULE module = nullptr;
    for (const wchar_t* name : {L"openxr_loader.dll", L"libopenxr_loader.dll"}) {
        module = LoadLibraryW((dir + name).c_str());
        if (!module) {
            module = LoadLibraryW(name);
        }
        if (module) {
            break;
        }
    }
    if (!module) {
        return false;
    }
    g.xr.GetInstanceProcAddr =
        reinterpret_cast<PFN_xrGetInstanceProcAddr>(GetProcAddress(module, "xrGetInstanceProcAddr"));
#else
    void* module = dlopen("libopenxr_loader.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!module) {
        return false;
    }
    g.xr.GetInstanceProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(module, "xrGetInstanceProcAddr"));
#endif
    return g.xr.GetInstanceProcAddr != nullptr;
}

void LoadFunctions(XrInstance instance) {
#define XR_FN(name)                                                                                                    \
    g.xr.GetInstanceProcAddr(instance, "xr" #name, reinterpret_cast<PFN_xrVoidFunction*>(&g.xr.name));
    XR_FUNCTIONS
#undef XR_FN
}

std::vector<const char*> Split(std::string& text) {
    std::vector<const char*> names;
    for (char& c : text) {
        if (c == ' ') {
            c = '\0';
        }
    }
    for (size_t i = 0; i < text.size();) {
        const size_t len = std::strlen(text.c_str() + i);
        if (len) {
            names.push_back(text.c_str() + i);
        }
        i += len + 1;
    }
    return names;
}

void Init() {
    if (const char* v = std::getenv("GR2_VR"); !v || v[0] != '1') {
        return; // flat play never touches the OpenXR runtime
    }
    if (!LoadLoader()) {
        Log("no openxr_loader.dll next to the executable or on PATH: VR off");
        return;
    }
    // Before an instance exists only xrCreateInstance may be looked up (asking for the others made the loader print a
    // "VUID-xrGetInstanceProcAddr-instance-parameter" error each at start-up); the rest after xrCreateInstance.
    g.xr.GetInstanceProcAddr(XR_NULL_HANDLE, "xrCreateInstance", reinterpret_cast<PFN_xrVoidFunction*>(&g.xr.CreateInstance));
    const char* extensions[] = {XR_KHR_VULKAN_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strcpy(info.applicationInfo.applicationName, "Gravity Rush 2 VR");
    std::strcpy(info.applicationInfo.engineName, "gr2_pc");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    info.enabledExtensionCount = 1;
    info.enabledExtensionNames = extensions;
    if (!g.xr.CreateInstance || !Check(g.xr.CreateInstance(&info, &g.instance), "xrCreateInstance")) {
        g.instance = XR_NULL_HANDLE;
        return;
    }
    LoadFunctions(g.instance);
    XrSystemGetInfo system_info{XR_TYPE_SYSTEM_GET_INFO};
    system_info.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!Check(g.xr.GetSystem(g.instance, &system_info, &g.system), "xrGetSystem (no headset or simulator?)")) {
        g.xr.DestroyInstance(g.instance);
        g.instance = XR_NULL_HANDLE;
        return;
    }
    u32 size = 0;
    g.xr.GetVulkanInstanceExtensionsKHR(g.instance, g.system, 0, &size, nullptr);
    g.instance_extension_text.resize(size);
    g.xr.GetVulkanInstanceExtensionsKHR(g.instance, g.system, size, &size, g.instance_extension_text.data());
    g.instance_extension_text.resize(size ? size - 1 : 0);
    g.instance_extensions = Split(g.instance_extension_text);
    Log("OpenXR instance ready; Vulkan instance extensions: %s", g.instance_extension_text.c_str());
}

// ---- small quaternion / matrix helpers (row-major 3x3 as float[9]) ----
void QuatToMat(const float q[4], float m[9]) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - w * z);     m[2] = 2 * (x * z + w * y);
    m[3] = 2 * (x * y + w * z);     m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z - w * x);
    m[6] = 2 * (x * z - w * y);     m[7] = 2 * (y * z + w * x);     m[8] = 1 - 2 * (x * x + y * y);
}

void MatToQuat(const float m[9], float q[4]) {
    const float tr = m[0] + m[4] + m[8];
    if (tr > 0.f) {
        const float s = std::sqrt(tr + 1.f) * 2.f;
        q[3] = 0.25f * s;
        q[0] = (m[7] - m[5]) / s;
        q[1] = (m[2] - m[6]) / s;
        q[2] = (m[3] - m[1]) / s;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        const float s = std::sqrt(1.f + m[0] - m[4] - m[8]) * 2.f;
        q[3] = (m[7] - m[5]) / s;
        q[0] = 0.25f * s;
        q[1] = (m[1] + m[3]) / s;
        q[2] = (m[2] + m[6]) / s;
    } else if (m[4] > m[8]) {
        const float s = std::sqrt(1.f + m[4] - m[0] - m[8]) * 2.f;
        q[3] = (m[2] - m[6]) / s;
        q[0] = (m[1] + m[3]) / s;
        q[1] = 0.25f * s;
        q[2] = (m[5] + m[7]) / s;
    } else {
        const float s = std::sqrt(1.f + m[8] - m[0] - m[4]) * 2.f;
        q[3] = (m[3] - m[1]) / s;
        q[0] = (m[2] + m[6]) / s;
        q[1] = (m[5] + m[7]) / s;
        q[2] = 0.25f * s;
    }
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int i = 0; i < 4; ++i) {
        q[i] /= n;
    }
}

void Mul3(const float a[9], const float b[9], float out[9]) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            out[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
        }
    }
}

void Transpose3(const float a[9], float out[9]) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            out[j * 3 + i] = a[i * 3 + j];
        }
    }
}

float Dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Rotation by angle (radians) about the unit axis a (Rodrigues); a = (0,1,0) gives the usual Ry.
void AxisRotation(const float a[3], float angle, float out[9]) {
    const float c = std::cos(angle), s = std::sin(angle), t = 1.f - c;
    out[0] = c + t * a[0] * a[0];        out[1] = t * a[0] * a[1] - s * a[2]; out[2] = t * a[0] * a[2] + s * a[1];
    out[3] = t * a[1] * a[0] + s * a[2]; out[4] = c + t * a[1] * a[1];        out[5] = t * a[1] * a[2] - s * a[0];
    out[6] = t * a[2] * a[0] - s * a[1]; out[7] = t * a[2] * a[1] + s * a[0]; out[8] = c + t * a[2] * a[2];
}

// Smallest rotation taking unit vector a to unit vector b (identity if they are opposite: never happens frame to frame).
void MinRotation(const float a[3], const float b[3], float out[9]) {
    const float v[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    const float c = Dot3(a, b);
    const float vx[9] = {0, -v[2], v[1], v[2], 0, -v[0], -v[1], v[0], 0};
    float vx2[9];
    Mul3(vx, vx, vx2);
    const float f = c > -0.99f ? 1.f / (1.f + c) : 0.f;
    for (int i = 0; i < 9; ++i) {
        out[i] = (i % 4 == 0 ? 1.f : 0.f) + (c > -0.99f ? vx[i] + vx2[i] * f : 0.f);
    }
}

// Heading (radians) of v in the plane perpendicular to up; for up = world y it is atan2(z, x) as before.
float Heading(const float v[3], const float up[3]) {
    float e1[3] = {1.f - up[0] * up[0], -up[0] * up[1], -up[0] * up[2]}; // world x without its up part
    float n = std::sqrt(Dot3(e1, e1));
    if (n < 0.1f) {
        e1[0] = -up[2] * up[0]; e1[1] = -up[2] * up[1]; e1[2] = 1.f - up[2] * up[2]; // up is about world x: use z
        n = std::sqrt(Dot3(e1, e1));
    }
    for (float& x : e1) {
        x /= n;
    }
    const float e2[3] = {e1[1] * up[2] - e1[2] * up[1], e1[2] * up[0] - e1[0] * up[2], e1[0] * up[1] - e1[1] * up[0]}; // e1 x up
    return std::atan2(Dot3(v, e2), Dot3(v, e1));
}

// The reference camera with the player's own stick turn applied: R_up(-yaw) * Cm0 * Rx(pitch) (yaw about Kat's up, world up on
// the ground, increasing the heading; pitch about the camera's own right axis, positive looking up).
void EffectiveCm0(const float cm0[9], const float up[3], float yaw_deg, float pitch_deg, float out[9]) {
    const float p = pitch_deg * 0.017453292f;
    float ru[9];
    AxisRotation(up, -yaw_deg * 0.017453292f, ru);
    const float rx[9] = {1, 0, 0, 0, std::cos(p), -std::sin(p), 0, std::sin(p), std::cos(p)};
    float tmp[9];
    Mul3(ru, cm0, tmp);
    Mul3(tmp, rx, out);
}

// Yaw-only reference of a head pose: rotation about +Y so that -Z (forward) matches the head's heading.
void MakeReference(const Pose& head, Pose& ref) {
    float m[9];
    QuatToMat(head.q, m);
    const float fx = -m[2], fz = -m[8]; // forward = R * (0,0,-1)
    const float yaw = std::atan2(-fx, -fz);
    ref.q[0] = 0;
    ref.q[1] = std::sin(yaw * 0.5f);
    ref.q[2] = 0;
    ref.q[3] = std::cos(yaw * 0.5f);
    std::memcpy(ref.p, head.p, sizeof(ref.p));
}

// Headset thread, each frame: where the head is (VIEW space in LOCAL space) at the display time.
void UpdateHead(XrTime time) {
    if (g.view_space == XR_NULL_HANDLE) {
        return;
    }
    if (const char* fake = std::getenv("GR2_VR_FAKE_HEAD")) {
        // Development: the head pose from a text file "yaw_deg pitch_deg x y z" (yaw positive = turning left), for
        // measurements without a headset. The file is re-read every frame.
        float yaw = 0, pitch = 0, x = 0, y = 0, z = 0;
        if (FILE* f = std::fopen(fake, "r")) {
            if (std::fscanf(f, "%f %f %f %f %f", &yaw, &pitch, &x, &y, &z) < 2) {
                yaw = pitch = 0;
            }
            std::fclose(f);
        }
        const float hy = yaw * 0.0087266463f, hp = pitch * 0.0087266463f; // half angles in radians
        const float qy[4] = {0, std::sin(hy), 0, std::cos(hy)}, qx[4] = {std::sin(hp), 0, 0, std::cos(hp)};
        std::scoped_lock lock{g.head_mutex};
        // q = qy * qx
        g.head.q[0] = qy[3] * qx[0] + qy[0] * qx[3] + qy[1] * qx[2] - qy[2] * qx[1];
        g.head.q[1] = qy[3] * qx[1] - qy[0] * qx[2] + qy[1] * qx[3] + qy[2] * qx[0];
        g.head.q[2] = qy[3] * qx[2] + qy[0] * qx[1] - qy[1] * qx[0] + qy[2] * qx[3];
        g.head.q[3] = qy[3] * qx[3] - qy[0] * qx[0] - qy[1] * qx[1] - qy[2] * qx[2];
        g.head.p[0] = x; g.head.p[1] = y; g.head.p[2] = z;
        g.head_valid = true;
        return;
    }
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(g.xr.LocateSpace(g.view_space, g.local_space, time, &location))) {
        return;
    }
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    if ((location.locationFlags & need) != need) {
        return;
    }
    {
        // The runtime's eye distance: the two views' positions in head (VIEW) space.
        static auto last = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (g.xr.LocateViews && now - last >= std::chrono::seconds(3)) {
            last = now;
            XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO};
            info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            info.displayTime = time;
            info.space = g.view_space;
            XrViewState state{XR_TYPE_VIEW_STATE};
            XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
            u32 count = 0;
            if (XR_SUCCEEDED(g.xr.LocateViews(g.session, &info, &state, 2, &count, views)) && count == 2) {
                const float dx = views[1].pose.position.x - views[0].pose.position.x;
                const float dy = views[1].pose.position.y - views[0].pose.position.y;
                const float dz = views[1].pose.position.z - views[0].pose.position.z;
                {
                    float tx = 0.f, ty = 0.f, mx = 1e9f, my = 1e9f;
                    for (const auto& v : views) {
                        mx = std::min({mx, std::tan(std::abs(v.fov.angleLeft)), std::tan(std::abs(v.fov.angleRight))});
                        my = std::min({my, std::tan(std::abs(v.fov.angleUp)), std::tan(std::abs(v.fov.angleDown))});
                        tx = std::max({tx, std::tan(std::abs(v.fov.angleLeft)), std::tan(std::abs(v.fov.angleRight))});
                        ty = std::max({ty, std::tan(std::abs(v.fov.angleUp)), std::tan(std::abs(v.fov.angleDown))});
                    }
                    if (tx > 0.1f && ty > 0.1f && (g.hs_tan_x.load() != tx || g.hs_tan_y.load() != ty)) {
                        g.hs_tan_x.store(tx);
                        g.hs_tan_y.store(ty);
                        g.hs_min_x.store(mx);
                        g.hs_min_y.store(my);
                        Log("headset field of view: half tangents x %.3f y %.3f (%.0f x %.0f degrees); narrowest side x %.3f y %.3f", tx, ty,
                            2.f * std::atan(tx) * 57.29578f, 2.f * std::atan(ty) * 57.29578f, mx, my);
                    }
                }
                const float ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
                static const bool forced = std::getenv("GR2_VR_IPD") != nullptr;
                if (ipd > 0.03f && ipd < 0.12f && !forced) {
                    g.ipd = ipd;
                }
            }
        }
    }
    const auto& o = location.pose.orientation;
    const auto& p = location.pose.position;
    // A real runtime can return a zero / NaN / unnormalised orientation around tracking loss or a session change: keep the
    // last good head pose instead of feeding it to the camera loop (divisions by the norm, atan2 of NaN, a NaN stick).
    float q[4] = {o.x, o.y, o.z, o.w};
    const float pos[3] = {p.x, p.y, p.z};
    const float norm = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!Finite3(q, 4) || !Finite3(pos, 3) || !std::isfinite(norm) || norm < 0.5f || norm > 2.f) {
        return;
    }
    for (float& c : q) {
        c /= norm;
    }
    std::scoped_lock lock{g.head_mutex};
    std::memcpy(g.head.q, q, sizeof(q));
    std::memcpy(g.head.p, pos, sizeof(pos));
    g.head_valid = true;
}


void Barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
             VkAccessFlags dst) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = src;
    barrier.dstAccessMask = dst;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VK_FN.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                               nullptr, 0, nullptr, 1, &barrier);
}

VkFormat UnormTwin(VkFormat format) {
    return format == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
}

bool PickFormat() {
    u32 count = 0;
    g.xr.EnumerateSwapchainFormats(g.session, 0, &count, nullptr);
    std::vector<int64_t> formats(count);
    g.xr.EnumerateSwapchainFormats(g.session, count, &count, formats.data());
    g.format = VK_FORMAT_UNDEFINED;
    for (const VkFormat wanted : {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
        for (const int64_t f : formats) {
            if (g.format == VK_FORMAT_UNDEFINED && VkFormat(f) == wanted) {
                g.format = wanted;
            }
        }
    }
    if (g.format == VK_FORMAT_UNDEFINED) {
        Log("the runtime offers no 8-bit sRGB swapchain format");
        return false;
    }
    return true;
}

void DestroyChain(Chain& chain) {
    if (chain.handle != XR_NULL_HANDLE) {
        // The previous xrEndFrame may still reference it (real compositors read layers asynchronously): retire it and
        // destroy it a few frames later (SweepDeadChains).
        g.dead_chains.push_back({chain.handle, g.total_ended + 6});
        chain.handle = XR_NULL_HANDLE;
        chain.images.clear();
        chain.has_content = false;
        chain.width = chain.height = 0;
    }
}

void SweepDeadChains() {
    for (auto it = g.dead_chains.begin(); it != g.dead_chains.end();) {
        if (g.total_ended >= it->frame) {
            g.xr.DestroySwapchain(it->handle);
            it = g.dead_chains.erase(it);
        } else {
            ++it;
        }
    }
}

bool CreateChain(Chain& chain, u32 width, u32 height, const char* what) {
    DestroyChain(chain);
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    info.format = g.format;
    info.sampleCount = 1;
    info.width = width;
    info.height = height;
    info.faceCount = 1;
    info.arraySize = 1;
    info.mipCount = 1;
    {
        QueueLock lock;
        if (!Check(g.xr.CreateSwapchain(g.session, &info, &chain.handle), "xrCreateSwapchain")) {
            chain.handle = XR_NULL_HANDLE;
            return false;
        }
    }
    u32 count = 0;
    g.xr.EnumerateSwapchainImages(chain.handle, 0, &count, nullptr);
    chain.images.assign(count, XrSwapchainImageVulkanKHR{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
    g.xr.EnumerateSwapchainImages(chain.handle, count, &count,
                                  reinterpret_cast<XrSwapchainImageBaseHeader*>(chain.images.data()));
    chain.width = width;
    chain.height = height;
    Log("%s swapchain %ux%u, VkFormat %d, %u images", what, width, height, int(g.format), count);
    return true;
}

// The presenter's thread: the screen ring at the frame's size (UNORM twin of the swapchain format).
bool MakeScreens(u32 width, u32 height, bool srgb, bool rgba) {
    if (g.screens && g.screens->width == width && g.screens->height == height && g.screens->srgb == srgb &&
        g.screens->rgba == rgba) {
        return true;
    }
    if (g.screens) {
        // The headset thread may still copy from the old ring and the game's queue may still write it: it goes to the
        // graveyard and is freed there once unreferenced and idle (never wait here: the headset's queue can be
        // waiting for a tick of this very submission).
        std::scoped_lock lock{g.graveyard_mutex};
        g.graveyard.push_back(g.screens);
    }
    auto set = std::make_shared<ScreenSet>();
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = rgba ? (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM)
                             : (srgb ? g.format : UnormTwin(g.format));
    image_info.extent = {width, height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkPhysicalDeviceMemoryProperties memory{};
    VK_FN.vkGetPhysicalDeviceMemoryProperties(g.physical_device, &memory);
    for (u32 i = 0; i < kRing; ++i) {
        if (VK_FN.vkCreateImage(g.device, &image_info, nullptr, &set->image[i]) != VK_SUCCESS) {
            set->image[i] = {};
            g.screens.reset();
            return false;
        }
        VkMemoryRequirements requirements{};
        VK_FN.vkGetImageMemoryRequirements(g.device, set->image[i], &requirements);
        u32 type = 0;
        for (; type < memory.memoryTypeCount; ++type) {
            if ((requirements.memoryTypeBits & (1u << type)) &&
                (memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
                break;
            }
        }
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize = requirements.size;
        alloc.memoryTypeIndex = type;
        if (VK_FN.vkAllocateMemory(g.device, &alloc, nullptr, &set->memory[i]) != VK_SUCCESS) {
            g.screens.reset();
            return false;
        }
        VK_FN.vkBindImageMemory(g.device, set->image[i], set->memory[i], 0);
    }
    set->width = width;
    set->height = height;
    set->srgb = srgb;
    set->rgba = rgba;
    g.screens = set;
    g.screen_next = 0;
    Log("screen ring %ux%u (%s%s)", width, height, srgb ? "sRGB" : "UNORM", rgba ? ", RGBA byte order" : "");
    return true;
}

// Headset thread: frees replaced rings nothing refers to any more, once the GPU is done with them.
void SweepGraveyard() {
    std::vector<std::shared_ptr<ScreenSet>> dead;
    {
        std::scoped_lock lock{g.graveyard_mutex};
        for (auto it = g.graveyard.begin(); it != g.graveyard.end();) {
            if (it->use_count() == 1) {
                dead.push_back(std::move(*it));
                it = g.graveyard.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& set : dead) {
        // Free a ring only when the GPU is provably done with it; otherwise put it back and retry on a later pass (never
        // destroy on a timeout, never vkQueueWaitIdle: both can hang or corrupt a loading transition).
        bool idle = true;
        if (set->semaphore && set->last_tick) {
            VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
            info.semaphoreCount = 1;
            info.pSemaphores = &set->semaphore;
            info.pValues = &set->last_tick;
            idle = VK_FN.vkWaitSemaphores(g.device, &info, 2'000'000) == VK_SUCCESS; // the game's last write into it
        }
        if (idle) { // our own last copy out of it: every copy fence is signalled (only this thread submits them)
            idle = VK_FN.vkWaitForFences(g.device, 3, g.fences.data(), VK_TRUE, 2'000'000) == VK_SUCCESS;
        }
        if (!idle) {
            std::scoped_lock lock{g.graveyard_mutex};
            g.graveyard.push_back(std::move(set));
            continue;
        }
        for (u32 i = 0; i < kRing; ++i) {
            VK_FN.vkDestroyImage(g.device, set->image[i], nullptr);
            VK_FN.vkFreeMemory(g.device, set->memory[i], nullptr);
        }
    }
}

VkCommandBuffer NextCommand() {
    const u32 i = g.next_cmd;
    g.next_cmd = (i + 1) % 3;
    VK_FN.vkWaitForFences(g.device, 1, &g.fences[i], VK_TRUE, UINT64_MAX);
    VK_FN.vkResetFences(g.device, 1, &g.fences[i]);
    VK_FN.vkResetCommandBuffer(g.cmds[i], 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_FN.vkBeginCommandBuffer(g.cmds[i], &begin);
    return g.cmds[i];
}

// Submits `cmd` on the game's queue once the frame's GPU work is done (the timeline semaphore's tick).
void SubmitCommand(VkCommandBuffer cmd, const Published& p) {
    VK_FN.vkEndCommandBuffer(cmd);
    const u32 i = (g.next_cmd + 2) % 3; // the one NextCommand just handed out
    VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    timeline.waitSemaphoreValueCount = 1;
    timeline.pWaitSemaphoreValues = &p.tick;
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.pNext = &timeline;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &p.semaphore;
    submit.pWaitDstStageMask = &stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    QueueLock lock;
    VK_FN.vkQueueSubmit(g.queue, 1, &submit, g.fences[i]);
}

// Headset thread: a new frame from the ring into the swapchain. False: nothing shown.
// Headset thread: a new frame from the ring into a swapchain (the quad's, or its eye's). False: nothing shown.
bool ShowEye(const Published& p, int eye_index, u32 ring_index) {
    if (g.format == VK_FORMAT_UNDEFINED || !p.semaphore || !p.set) {
        return false;
    }
    const bool scene = p.has_pose;
    const int eye = p.stereo ? eye_index : 0;
    Chain& chain = scene ? g.eye_chain[eye] : g.quad;
    if ((chain.width != p.width || chain.height != p.height || chain.handle == XR_NULL_HANDLE) &&
        !CreateChain(chain, p.width, p.height, scene ? (eye ? "right eye" : "left eye") : "screen")) {
        return false;
    }
    // The copy command slot this frame will use must be free. It is signalled when its previous copy ran, which waits for
    // the game's timeline tick: if the game never reaches that tick (a loading transition), skip the frame instead of
    // hanging the headset thread (a hung thread stops xrWaitFrame/xrEndFrame and the runtime treats the app as dead).
    SetPhase("copy slot fence");
    if (VK_FN.vkWaitForFences(g.device, 1, &g.fences[g.next_cmd], VK_TRUE, 50'000'000) != VK_SUCCESS) {
        static auto last_log = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (now - last_log > std::chrono::seconds(2)) {
            last_log = now;
            Log("warning: copy slot %u not free after 50 ms (game GPU tick %llu not reached?): frame skipped", g.next_cmd,
                (unsigned long long)p.tick);
        }
        return false;
    }
    u32 index = 0;
    SetPhase("xrAcquireSwapchainImage");
    {
        QueueLock lock;
        XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        if (!Check(g.xr.AcquireSwapchainImage(chain.handle, &acquire, &index), "xrAcquireSwapchainImage")) {
            DestroyChain(chain); // recreated on the next frame
            return false;
        }
    }
    SetPhase("xrWaitSwapchainImage");
    XrSwapchainImageWaitInfo image_wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    image_wait.timeout = 100'000'000; // 100 ms per try, ~2 s in all
    XrResult waited = XR_TIMEOUT_EXPIRED;
    for (int tries = 0; tries < 20 && waited == XR_TIMEOUT_EXPIRED && !g.quit; ++tries) {
        waited = g.xr.WaitSwapchainImage(chain.handle, &image_wait);
    }
    if (waited != XR_SUCCESS) {
        Log("warning: xrWaitSwapchainImage gave %d: swapchain dropped and recreated", int(waited));
        DestroyChain(chain);
        return false;
    }
    SetPhase("copy record/submit");
    const VkCommandBuffer cmd = NextCommand();
    const VkImage target = chain.images[index].image;
    Barrier(cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.extent = {p.width, p.height, 1};
    VK_FN.vkCmdCopyImage(cmd, p.set->image[ring_index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    Barrier(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
    SubmitCommand(cmd, p);
    {
        QueueLock lock;
        XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        g.xr.ReleaseSwapchainImage(chain.handle, &release);
    }
    chain.has_content = true;
    if (scene) {
        // This eye's newest image and the head pose / frustum it was rendered with.
        auto& layer = g.eye_layer[eye];
        layer.valid = true;
        layer.pose = p.pose;
        layer.tan_x = p.tan_x;
        layer.tan_y = p.tan_y;
        if (!p.stereo) { // mono: the same image for both eyes
            g.eye_layer[1 - eye] = layer;
        }
    }
    ++g.frames_shown;
    return true;
}

bool Show(const Published& p) {
    if (p.stereo) { // native stereo: the left eye's image, then the right eye's, from the same frame
        const bool left = ShowEye(p, 0, p.index);
        const bool right = ShowEye(p, 1, p.index_r);
        return left && right;
    }
    return ShowEye(p, 0, p.index);
}

void EndFrame(const XrFrameState& state, bool scene_mode) {
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
    end.displayTime = state.predictedDisplayTime;
    end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView views[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                 {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    const XrCompositionLayerBaseHeader* layers[1] = {reinterpret_cast<XrCompositionLayerBaseHeader*>(&quad)};
    const bool any_eye = g.eye_layer[0].valid || g.eye_layer[1].valid;
    const auto usable = [](int e) { return g.eye_chain[e].handle != XR_NULL_HANDLE && g.eye_chain[e].has_content; };
    if (state.shouldRender && scene_mode && any_eye && (usable(0) || usable(1))) {
        // 3D scene: each eye shows its own newest render (alternate-eye rendering) from the head pose it was
        // rendered with, shifted half the eye distance to its side; an eye not rendered yet shows the other's.
        for (int eye = 0; eye < 2; ++eye) {
            const int src = (g.eye_layer[eye].valid && usable(eye)) ? eye : 1 - eye;
            const auto& layer = g.eye_layer[src];
            auto& view = views[eye];
            float m[9];
            QuatToMat(layer.pose.q, m);
            const float side = (eye ? 0.5f : -0.5f) * g.ipd;
            view.pose.orientation = {layer.pose.q[0], layer.pose.q[1], layer.pose.q[2], layer.pose.q[3]};
            view.pose.position = {layer.pose.p[0] + m[0] * side, layer.pose.p[1] + m[3] * side,
                                  layer.pose.p[2] + m[6] * side};
            // Bigger layer frustum = the picture is stretched over more of the view (magnified, edges cropped). Auto: just
            // enough that it covers the headset's whole field of view, no bars.
            float zoom = g.zoom;
            if (g.zoom_auto) {
                const float hx = g.hs_tan_x.load(), hy = g.hs_tan_y.load();
                if (hx > 0.f && hy > 0.f) {
                    // fit: the whole picture visible (bars); fill: no bars (edges cropped); zoom_fill picks in between.
                    const float fit = std::min(hx / layer.tan_x, hy / layer.tan_y);
                    const float fill = std::max(hx / layer.tan_x, hy / layer.tan_y);
                    zoom = std::max(0.5f, fit + g.zoom_fill * (fill - fit));
                    // debug log only, and at most every 2 s (the zoom glides a little every frame while the game's FOV moves)
                    static float logged = 0.f;
                    static auto logged_at = std::chrono::steady_clock::time_point{};
                    const auto zoom_now = std::chrono::steady_clock::now();
                    if (Verbose() && std::abs(logged - zoom) > 0.01f * zoom && zoom_now - logged_at >= std::chrono::seconds(2)) {
                        logged = zoom;
                        logged_at = zoom_now;
                        Log("zoom: picture tan %.3f x %.3f, headset %.3f x %.3f: fit %.3f fill %.3f -> %.3f", layer.tan_x,
                            layer.tan_y, hx, hy, fit, fill, zoom);
                    }
                }
            }
            {
                const float hx = g.hs_tan_x.load(), hy = g.hs_tan_y.load();
                if (hx > 0.f && hy > 0.f) {
                    // The layer is symmetric, so every eye always shows only the narrowest side (nasal) of its field of view:
                    // fit the HUD into that, not into the widest side (which cropped the HUD at the edges, 2026-11-13).
                    const float mx = g.hs_min_x.load() > 0.f ? g.hs_min_x.load() : hx;
                    const float my = g.hs_min_y.load() > 0.f ? g.hs_min_y.load() : hy;
                    g.ui_fit.store(std::clamp(std::min(mx / (layer.tan_x * zoom), my / (layer.tan_y * zoom)), 0.2f, 1.f));
                }
            }
            const float tx = layer.tan_x * zoom, ty = layer.tan_y * zoom;
            view.fov = {-std::atan(tx), std::atan(tx), std::atan(ty), -std::atan(ty)};
            view.subImage.swapchain = g.eye_chain[src].handle;
            view.subImage.imageRect = {{0, 0}, {s32(g.eye_chain[src].width), s32(g.eye_chain[src].height)}};
        }
        projection.space = g.local_space;
        projection.viewCount = 2;
        projection.views = views;
        layers[0] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&projection);
        end.layerCount = 1;
        end.layers = layers;
    } else if (state.shouldRender && !scene_mode && g.quad.has_content && g.quad.handle != XR_NULL_HANDLE) {
        // The screen: 3 m wide, 2.5 m ahead of where the head was when the session started.
        quad.space = g.local_space;
        quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        quad.subImage.swapchain = g.quad.handle;
        quad.subImage.imageRect = {{0, 0}, {s32(g.quad.width), s32(g.quad.height)}};
        quad.pose.orientation.w = 1.f;
        quad.pose.position = {0.f, 0.f, -2.5f};
        quad.size = {3.f, 3.f * float(g.quad.height) / float(g.quad.width)};
        end.layerCount = 1;
        end.layers = layers;
    }
    SetPhase("xrEndFrame");
    QueueLock lock;
    g.xr.EndFrame(g.session, &end);
    ++g.frames_ended;
    ++g.total_ended;
}

void PollEvents() {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (g.xr.PollEvent(g.instance, &event) == XR_SUCCESS) {
        if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            // The player recentred in the headset's own menu: the LOCAL space moves, so the reference (made in the old space)
            // is redone once the change is in effect (a little later: the event comes before the new space applies).
            const auto& changed = reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(event);
            if (changed.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL) {
                g.recenter_at.store((std::chrono::steady_clock::now() + std::chrono::milliseconds(300)).time_since_epoch().count());
                Log("recentre: the headset's own recentre (its reference space changed)");
            }
        } else if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto& changed = reinterpret_cast<const XrEventDataSessionStateChanged&>(event);
            g.session_state = changed.state;
            Log("session state %d", int(changed.state));
            if (changed.state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
                begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                g.running = Check(g.xr.BeginSession(g.session, &begin), "xrBeginSession");
            } else if (changed.state == XR_SESSION_STATE_STOPPING) {
                g.xr.EndSession(g.session);
                g.running = false;
            } else if (changed.state == XR_SESSION_STATE_EXITING || changed.state == XR_SESSION_STATE_LOSS_PENDING) {
                // The runtime ended the session (headset off / runtime restart): stop submitting frames, never block the game.
                Log("session ending (state %d): the game continues on the flat screen", int(changed.state));
                g.running = false;
            }
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

// True when the game's GPU work for `p` has finished (its timeline tick was reached). Waits up to `wait_ns` for it. The
// copy into the headset's swapchain is only queued for a frame that is finished, so the headset queue never holds work that
// waits on a tick the game may not reach (a loading transition).
bool GameFrameFinished(const Published& p, u64 wait_ns) {
    if (!p.semaphore || p.tick == 0) {
        return true;
    }
    u64 value = 0;
    if (VK_FN.vkGetSemaphoreCounterValue(g.device, p.semaphore, &value) != VK_SUCCESS) {
        return false; // device trouble: show nothing new rather than queue work on it
    }
    if (value >= p.tick) {
        return true;
    }
    if (wait_ns == 0) {
        return false;
    }
    VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    info.semaphoreCount = 1;
    info.pSemaphores = &p.semaphore;
    info.pValues = &p.tick;
    return VK_FN.vkWaitSemaphores(g.device, &info, wait_ns) == VK_SUCCESS;
}

void FrameLoop() {
    // OpenXR call order: every xrWaitFrame must be followed by a successful xrBeginFrame before the next xrWaitFrame (a
    // second wait without a begin can block forever). So after a failed begin the loop retries the begin with the same
    // frame state and does not wait again; a session that stops resets the order.
    XrFrameState state{XR_TYPE_FRAME_STATE};
    bool need_begin = false;
    int begin_failures = 0;
    while (!g.quit) {
        SetPhase("poll events / sweep");
        PollEvents();
        SweepGraveyard();
        SweepDeadChains();
        if (!g.running) {
            SetPhase("idle (session not running)");
            need_begin = false;
            begin_failures = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        if (!need_begin) {
            state = {XR_TYPE_FRAME_STATE};
            XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
            SetPhase("xrWaitFrame");
            if (!Check(g.xr.WaitFrame(g.session, &wait, &state), "xrWaitFrame")) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            need_begin = true;
            SetPhase("locate head");
            UpdateHead(state.predictedDisplayTime); // the game's next frame renders with this head
            if (const auto at = g.recenter_at.load();
                at != 0 && std::chrono::steady_clock::now().time_since_epoch().count() >= at) {
                g.recenter_at.store(0);
                std::scoped_lock lock{g.head_mutex};
                g.recenter_pending = true; // NoteCamera makes the new reference at the next 3D frame
            }
#ifdef _WIN32
            if (HeadMode()) {
                HeadCamPublish(); // head camera: the newest head pose for the game's next camera copy
            }
#endif
        }
        SetPhase("xrBeginFrame");
        bool retry_begin = false;
        {
            QueueLock lock;
            XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
            const XrResult begun = g.xr.BeginFrame(g.session, &begin);
            if (XR_FAILED(begun)) {
                // Not begun: keep need_begin (no new xrWaitFrame), look at the session events at the top of the loop
                // (SESSION_NOT_RUNNING after a stop) and try again shortly. Logged on the first failure and then rarely.
                if (begin_failures++ % 200 == 0) {
                    Log("xrBeginFrame failed (%d), retrying without a new xrWaitFrame (%d so far)", int(begun),
                        begin_failures);
                }
                retry_begin = true;
            } else {
                begin_failures = 0;
                need_begin = false;
            }
        }
        if (retry_begin) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        SetPhase("show newest frame");
        Published newest;
        {
            std::scoped_lock lock{g.publish_mutex};
            newest = g.published;
        }
        // Only a frame whose GPU work is done is copied (waiting at most 4 ms for it): an unfinished one is left for the next
        // headset frame (the previous layer is shown again), so a game that stalls never leaves work queued on our queue.
        if (state.shouldRender && newest.serial > g.shown_serial && GameFrameFinished(newest, 4'000'000)) {
            g.shown_serial = newest.serial;
            if (Show(newest)) {
                g.layer = newest;
                g.scene_mode = newest.has_pose; // the newest frame decides: 3D scene or the floating screen
                if (!g.scene_mode) {
                    g.eye_layer[0].valid = g.eye_layer[1].valid = false;
                }
            }
        }
        EndFrame(state, g.scene_mode);
        const auto now = std::chrono::steady_clock::now();
        {
            static auto last_pose_log = now;
            if (Verbose() && now - last_pose_log >= std::chrono::seconds(2)) {
                last_pose_log = now;
                const auto angles = [](const Pose& pose, float& yaw, float& pitch) {
                    float m[9];
                    QuatToMat(pose.q, m);
                    yaw = std::atan2(-(-m[2]), -(-m[8])) * 57.29578f; // forward = (-m2, -m5, -m8)
                    pitch = std::asin(std::clamp(-m[5], -1.f, 1.f)) * 57.29578f;
                };
                float hy, hp, ly, lp;
                {
                    std::scoped_lock lock{g.head_mutex};
                    angles(g.head, hy, hp);
                    angles(g.layer.pose, ly, lp);
                }
                Log("adjust: calls %llu not_running %llu sig_fail %llu no_head %llu ok %llu",
                    (unsigned long long)g.dbg_calls.load(), (unsigned long long)g.dbg_not_running.load(),
                    (unsigned long long)g.dbg_sig_fail.load(), (unsigned long long)g.dbg_no_head.load(),
                    (unsigned long long)g.dbg_ok.load());
                Log("pose: head yaw %.1f pitch %.1f | layer yaw %.1f pitch %.1f (has_pose %d, shown_serial %llu)", hy, hp,
                    ly, lp, int(g.layer.has_pose), (unsigned long long)g.shown_serial);
            }
        }
        if (now - g.report_since >= std::chrono::seconds(5)) {
            if (Verbose()) {
                Log("headset frames ended %llu, game frames shown %llu in 5 s", (unsigned long long)g.frames_ended,
                    (unsigned long long)g.frames_shown);
            }
            g.frames_ended = g.frames_shown = 0;
            g.report_since = now;
        }
    }
}

} // namespace

bool Active() {
    return g.instance != XR_NULL_HANDLE;
}

bool WantsDisplayBuffer() {
    static const bool window_frame = std::getenv("GR2_VR_WINDOW_FRAME") != nullptr;
    return g.session != XR_NULL_HANDLE && !window_frame;
}

u32 QueueCount(VkPhysicalDevice physical_device, u32 queue_family, u32 used) {
    std::call_once(g.init_once, Init);
    if (!Active() || (std::getenv("GR2_VR_SHARED_QUEUE") && std::getenv("GR2_VR_SHARED_QUEUE")[0] == '1')) {
        return used;
    }
    u32 count = 0;
    VK_FN.vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    VK_FN.vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &count, families.data());
    if (queue_family < count && families[queue_family].queueCount > used) {
        g.queue_index = used;
        return used + 1;
    }
    return used;
}

const std::vector<const char*>& InstanceExtensions() {
    std::call_once(g.init_once, Init);
    return g.instance_extensions;
}

const std::vector<const char*>& DeviceExtensions(VkInstance instance, VkPhysicalDevice physical_device) {
    if (!Active() || g.device_extensions_queried) {
        return g.device_extensions;
    }
    g.device_extensions_queried = true;
    VkPhysicalDevice wanted{};
    if (Check(g.xr.GetVulkanGraphicsDeviceKHR(g.instance, g.system, instance, &wanted),
              "xrGetVulkanGraphicsDeviceKHR") &&
        wanted != physical_device) {
        Log("warning: the headset's GPU is not the one the renderer chose");
    }
    u32 size = 0;
    g.xr.GetVulkanDeviceExtensionsKHR(g.instance, g.system, 0, &size, nullptr);
    g.device_extension_text.resize(size);
    g.xr.GetVulkanDeviceExtensionsKHR(g.instance, g.system, size, &size, g.device_extension_text.data());
    g.device_extension_text.resize(size ? size - 1 : 0);
    g.device_extensions = Split(g.device_extension_text);
    Log("Vulkan device extensions: %s", g.device_extension_text.c_str());
    return g.device_extensions;
}

void OnDeviceCreated(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, u32 queue_family) {
    if (!Active()) {
        return;
    }
    XrGraphicsRequirementsVulkanKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    g.xr.GetVulkanGraphicsRequirementsKHR(g.instance, g.system, &requirements);
    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding.instance = instance;
    binding.physicalDevice = physical_device;
    binding.device = device;
    binding.queueFamilyIndex = queue_family;
    g.own_queue = g.queue_index != 0;
    binding.queueIndex = g.queue_index; // the headset's own queue when the device was made with two
    XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
    info.next = &binding;
    info.systemId = g.system;
    g.device = device;
    g.physical_device = physical_device;
    VK_FN.vkGetDeviceQueue(device, queue_family, g.queue_index, &g.queue);
    if (!Check(g.xr.CreateSession(g.instance, &info, &g.session), "xrCreateSession")) {
        g.session = XR_NULL_HANDLE;
        return;
    }
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = queue_family;
    VK_FN.vkCreateCommandPool(device, &pool_info, nullptr, &g.pool);
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = g.pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 3;
    VK_FN.vkAllocateCommandBuffers(device, &alloc, g.cmds.data());
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (VkFence& fence : g.fences) {
        VK_FN.vkCreateFence(device, &fence_info, nullptr, &fence);
    }
    XrReferenceSpaceCreateInfo space{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    space.poseInReferenceSpace.orientation.w = 1.f;
    Check(g.xr.CreateReferenceSpace(g.session, &space, &g.local_space), "xrCreateReferenceSpace");
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    Check(g.xr.CreateReferenceSpace(g.session, &space, &g.view_space), "xrCreateReferenceSpace (view)");
    PickFormat();
    if (Vulkan::Vr::Multiview::Enabled()) { // native stereo (GR2_VR_STEREO=mv); otherwise one mono image for both eyes
        g.stereo_mv = true;
    }
    if (const char* e = std::getenv("GR2_VR_SCALE")) {
        g.world_scale = float(std::atof(e));
    }
    if (const char* e = std::getenv("GR2_VR_IPD")) {
        g.ipd = float(std::atof(e));
    }
    if (const char* e = std::getenv("GR2_VR_ZOOM")) {
        g.zoom_auto = !std::strcmp(e, "auto");
        g.zoom = g.zoom_auto ? 1.f : std::clamp(float(std::atof(e)), 0.5f, 4.f);
    }
#ifdef _WIN32
#endif
    if (const char* e = std::getenv("GR2_VR_ZOOM_FILL")) {
        g.zoom_fill = std::clamp(float(std::atof(e)), 0.f, 1.f);
    }
    if (const char* e = std::getenv("GR2_VR_FOLLOW_GAIN")) {
        g.follow_gain = std::clamp(float(std::atof(e)), 0.3f, 3.f);
    }
    Log("session created (stereo: %s, eye distance %.3f m, %.2f game units per metre, %s queue)",
        g.stereo_mv ? "native stereo (multiview)" : "mono", g.ipd, g.world_scale, g.own_queue ? "its own" : "the game's");
    SetPhase("starting");
    g.thread = std::thread{FrameLoop};
    // Watchdog (own thread, touches nothing but atomics and the log): names the headset-thread stage that lasts too long,
    // so a freeze on a real runtime shows up in the log as "stuck in <stage>" instead of silence.
    std::thread{[] {
        std::chrono::steady_clock::rep reported_since = 0;
        double next_report = 1.0; // seconds in the same stage before the next line: 1 s, then every 5 s
        while (!g.quit) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const auto since = g.phase_since.load();
            const char* phase = g.phase.load();
            const double stuck =
                std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch() -
                                              std::chrono::steady_clock::duration(since))
                    .count();
            if (since != reported_since) {
                reported_since = since;
                next_report = 1.0;
            }
            if (stuck >= next_report && std::strncmp(phase, "idle", 4) != 0) {
                next_report = stuck + 5.0;
                size_t ring_backlog = 0;
                {
                    std::scoped_lock lock{g.graveyard_mutex};
                    ring_backlog = g.graveyard.size();
                }
                Log("WATCHDOG: headset thread has been in '%s' for %.1f s (session state %d, running %d, retired rings %zu, "
                    "frames ended %llu)",
                    phase, stuck, int(g.session_state), int(g.running), ring_backlog, (unsigned long long)g.total_ended);
            }
        }
    }}.detach();
}

void RecordFrame(vk::CommandBuffer cmd, vk::Image frame, vk::ImageLayout layout, u32 width, u32 height, bool srgb,
                 bool rgba_ring, bool stereo_layers) {
    g.pending = {};
    g.record_count.fetch_add(1);
    // The eye image's size: the buffer's own, or scaled to GR2_VR_EYE_HEIGHT (same aspect) - the headset's resolution
    // is independent of the game's (a 4K render supersampled for a Quest, or the game's tier as is).
    static const u32 eye_height = [] {
        const char* e = std::getenv("GR2_VR_EYE_HEIGHT");
        return e ? u32(std::atoi(e)) : 0u;
    }();
    const u32 out_h = (eye_height && eye_height < height) ? eye_height : height;
    const u32 out_w = (out_h == height) ? width : u32(std::lround(double(width) * out_h / height)) & ~1u;
    if (!g.session || g.format == VK_FORMAT_UNDEFINED || !MakeScreens(out_w, out_h, srgb, rgba_ring)) {
        return;
    }
    const VkCommandBuffer c = cmd;
    const bool two_eyes = stereo_layers && g.stereo_mv;
    const u32 index = g.screen_next;
    g.screen_next = (index + 1) % kRing;
    const u32 index_r = two_eyes ? g.screen_next : index;
    if (two_eyes) {
        g.screen_next = (index_r + 1) % kRing;
    }
    const VkImage target = g.screens->image[index];
    // The post pass wrote `frame` (General): make its writes visible to the blit.
    VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    done.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    done.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VK_FN.vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &done, 0,
                               nullptr, 0, nullptr);
    Barrier(c, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {s32(width), s32(height), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {s32(out_w), s32(out_h), 1};
    VK_FN.vkCmdBlitImage(c, VkImage(frame), VkImageLayout(layout), target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                         VK_FILTER_LINEAR);
    Barrier(c, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    if (two_eyes) { // the right eye: layer 1 of the stereo image
        const VkImage target_r = g.screens->image[index_r];
        Barrier(c, target_r, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageBlit blit_r = blit;
        blit_r.srcSubresource.baseArrayLayer = 1;
        VK_FN.vkCmdBlitImage(c, VkImage(frame), VkImageLayout(layout), target_r, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                             &blit_r, VK_FILTER_LINEAR);
        Barrier(c, target_r, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    }
    g.pending.set = g.screens;
    g.pending.index = index;
    g.pending.index_r = index_r;
    g.pending.stereo = two_eyes;
    g.pending.width = out_w;
    g.pending.height = out_h;
    {
        // A frame is a 3D scene frame when the camera constants were seen since the last recorded frame.
        std::scoped_lock lock{g.head_mutex};
        const bool scene = g.render_valid;
        g.pending.scene = scene;
#ifdef _WIN32
        FovLockFrame(scene);
#endif
        if (scene) {
            g.pending.has_pose = true;
            g.pending.pose = g.render_pose;
            g.pending.tan_x = g.render_tan_x;
            g.pending.tan_y = g.render_tan_y;
            {
                // Steer the game's camera toward the head: target forward = (camera at recentre * head movement) axis 2;
                // yaw error (heading, degrees) and pitch error drive the right stick (calibrated: ~170 deg/s per unit of
                // x, positive turning toward larger heading; ~100 deg/s per unit of y, positive looking down).
                float dt = 0.f;
                {
                    // The player's own stick moves the reference: yaw about world up, pitch about the camera's right axis
                    // (same rates as the calibration), in game seconds since the last frame; a recentre clears it.
                    const auto t_now = std::chrono::steady_clock::now();
                    dt = std::min(0.1f, std::chrono::duration<float>(t_now - g.last_record).count());
                    g.last_record = t_now;
                    const float ux = g.user_x.load(), uy = g.user_y.load();
                    if (std::abs(ux) > 0.08f) {
                        g.user_yaw += ux * 170.f * dt;
                    }
                    if (std::abs(uy) > 0.08f) {
                        g.user_pitch = std::clamp(g.user_pitch - uy * 100.f * dt, -60.f, 60.f);
                    }
                }
                if (!HeadMode() && g.cm0_valid && g.cm_now_valid) {
                    float target[3], now[3], cm0e[9];
                    EffectiveCm0(g.cm0, g.up, g.user_yaw, g.user_pitch, cm0e);
                    for (int k = 0; k < 3; ++k) {
                        now[k] = -g.cm_now[k * 3 + 2];
                    }
                    {
                        // Target = the recentre view with the head's yaw turned about Kat's up (world up on the ground) and the
                        // head's pitch added to the view's pitch (clamped to what the game's camera can reach). Applying the
                        // head's rotation in the tilted camera frame made large turns demand an unreachable pitch.
                        const float hfx = -g.head_rel[2], hfy = -g.head_rel[5], hfz = -g.head_rel[8]; // head forward, ref axes
                        const float yaw_d = std::atan2(hfx, -hfz);
                        const float pitch_d = std::asin(std::clamp(hfy, -1.f, 1.f));
                        const float f0[3] = {-cm0e[2], -cm0e[5], -cm0e[8]};   // recentre view forward
                        const float r0[3] = {cm0e[0], cm0e[3], cm0e[6]};      // its right axis
                        const float* up = g.up;
                        const float p0 = std::asin(std::clamp(Dot3(f0, up), -1.f, 1.f));
                        const float pt = std::clamp(p0 + pitch_d, -0.87f, 0.87f); // +-50 deg
                        const float df = Dot3(f0, up), dr = Dot3(r0, up);
                        float hf[3], hr[3];
                        for (int k = 0; k < 3; ++k) {
                            hf[k] = f0[k] - df * up[k];
                            hr[k] = r0[k] - dr * up[k];
                        }
                        const float nf = std::sqrt(Dot3(hf, hf)), nr = std::sqrt(Dot3(hr, hr));
                        if (nf > 1e-4f && nr > 1e-4f) {
                            for (int k = 0; k < 3; ++k) {
                                hf[k] /= nf;
                                hr[k] /= nr;
                            }
                            for (int k = 0; k < 3; ++k) {
                                const float h = hf[k] * std::cos(yaw_d) + hr[k] * std::sin(yaw_d);
                                target[k] = h * std::cos(pt) + up[k] * std::sin(pt);
                            }
                        } else {
                            for (int k = 0; k < 3; ++k) {
                                target[k] = now[k]; // looking straight up/down: no yaw reference, hold
                            }
                        }
                    }
                    const float rad = 57.29578f;
                    float ey = (Heading(target, g.up) - Heading(now, g.up)) * rad;
                    ey = std::fmod(ey + 540.f, 360.f) - 180.f;
                    float ep = (std::asin(std::clamp(Dot3(target, g.up), -1.f, 1.f)) -
                                std::asin(std::clamp(Dot3(now, g.up), -1.f, 1.f))) * rad;
                    // Divergence guard (2026-11-13): while the game steers its own camera (gravity fall, tumbling, camera
                    // transitions) the stick no longer controls it, so a big error that does not shrink made the loop push at
                    // full deflection for seconds and the picture spin around the player. Release the stick; once the game's
                    // camera has settled, recentre so the head's present direction = the game's present view.
                    static bool hold = false;
                    {
                        static float t_check = 0.f, e_check = 0.f, t_big = 0.f, t_still = 0.f, prev_now[3] = {0, 0, 0};
                        const float e_now = std::hypot(ey, ep);
                        const float dot = std::clamp(now[0] * prev_now[0] + now[1] * prev_now[1] + now[2] * prev_now[2], -1.f, 1.f);
                        const float cam_step = std::acos(dot) * rad; // degrees the game's camera turned since the last frame
                        std::memcpy(prev_now, now, sizeof(prev_now));
                        t_check += dt;
                        t_big = e_now > 45.f ? t_big + dt : 0.f;
                        if (!hold) {
                            if (t_check >= 1.0f) {
                                if (e_now > 45.f && e_check > 45.f && e_now > e_check - 10.f) {
                                    hold = true; // a second ago it was as far off and has not come closer
                                }
                                t_check = 0.f;
                                e_check = e_now;
                            }
                            if (t_big > 3.0f) {
                                hold = true;
                            }
                            if (hold) {
                                t_still = 0.f;
                                Log("follow: game camera not following the stick (error %.0f deg): stick released", e_now);
                            }
                        } else {
                            t_still = cam_step < 0.3f ? t_still + dt : 0.f;
                            if (e_now < 20.f || t_still > 0.4f) {
                                if (e_now >= 20.f) {
                                    g.recenter_pending = true;
                                    Log("follow: game camera settled (error %.0f deg): recentring", e_now);
                                }
                                hold = false;
                                t_check = 0.f;
                                e_check = e_now;
                                t_big = 0.f;
                            }
                        }
                    }
                    const float gain_x = g.follow_gain / (170.f * 0.15f), gain_y = g.follow_gain / (100.f * 0.15f);
                    float sx = std::abs(ey) < 0.25f ? 0.f : std::clamp(ey * gain_x, -std::min(1.f, 0.7f * g.follow_gain), std::min(1.f, 0.7f * g.follow_gain));
                    float sy = std::abs(ep) < 0.25f ? 0.f : std::clamp(-ep * gain_y, -std::min(1.f, 0.5f * g.follow_gain), std::min(1.f, 0.5f * g.follow_gain));
                    if (hold) {
                        sx = sy = 0.f;
                    }
                    if (!std::isfinite(sx) || !std::isfinite(sy)) {
                        sx = sy = 0.f; // never hand the game's pad a NaN
                    }
                    g.stick_x.store(sx);
                    g.stick_y.store(sy);
                    {
                        // Telemetry for the "camera shakes at rest" question: error size, how often the stick is on,
                        // how often its direction flips (hunting) and the head's own movement.
                        static int n = 0, active = 0, flips = 0, lev_frames = 0;
                        static double sum_ey = 0, sum_ep = 0, sum_head = 0;
                        static float prev_sx = 0.f, prev_head[3] = {0, 0, 0};
                        // How the game's camera really answers the stick, about Kat's up (deg/s per unit of stick, from the
                        // previous frame's command): x should turn the heading (+170) and y the pitch (-100); big cross terms
                        // or a reversed sign mean the turn axis is not what the loop assumes.
                        static float last_cmd_x = 0.f, last_cmd_y = 0.f, last_now[3] = {0, 0, 0};
                        static double sxx = 0, sx_yaw = 0, sx_pitch = 0, syy = 0, sy_pitch = 0, sy_yaw = 0, tilt_sum = 0, tilt_max = 0;
                        if (dt > 1e-4f && Dot3(last_now, last_now) > 0.5f) {
                            float yaw_rate = (Heading(now, g.up) - Heading(last_now, g.up)) * rad;
                            yaw_rate = (std::fmod(yaw_rate + 540.f, 360.f) - 180.f) / dt;
                            const float pitch_rate = (std::asin(std::clamp(Dot3(now, g.up), -1.f, 1.f)) -
                                                      std::asin(std::clamp(Dot3(last_now, g.up), -1.f, 1.f))) * rad / dt;
                            sxx += last_cmd_x * last_cmd_x;
                            sx_yaw += last_cmd_x * yaw_rate;
                            sx_pitch += last_cmd_x * pitch_rate;
                            syy += last_cmd_y * last_cmd_y;
                            sy_pitch += last_cmd_y * pitch_rate;
                            sy_yaw += last_cmd_y * yaw_rate;
                        }
                        last_cmd_x = sx;
                        last_cmd_y = sy;
                        std::memcpy(last_now, now, sizeof(last_now));
                        {
                            const double tilt = std::acos(std::clamp(double(g.up[1]), -1.0, 1.0)) * rad;
                            tilt_sum += tilt;
                            tilt_max = std::max(tilt_max, tilt);
                        }
                        lev_frames += g.levitating.load() ? 1 : 0;
                        ++n;
                        sum_ey += std::abs(ey);
                        sum_ep += std::abs(ep);
                        active += (sx != 0.f || sy != 0.f);
                        flips += (sx * prev_sx < 0.f);
                        prev_sx = sx != 0.f ? sx : prev_sx;
                        const float hd = std::abs(g.head.p[0] - prev_head[0]) + std::abs(g.head.p[1] - prev_head[1]) +
                                         std::abs(g.head.p[2] - prev_head[2]);
                        sum_head += hd;
                        std::memcpy(prev_head, g.head.p, sizeof(prev_head));
                        if (n >= 120 && !Verbose()) {
                            n = active = flips = lev_frames = 0;
                            sum_ey = sum_ep = sum_head = 0;
                            sxx = sx_yaw = sx_pitch = syy = sy_pitch = sy_yaw = tilt_sum = tilt_max = 0;
                        }
                        if (n >= 120) {
                            Log("follow: mean |yaw err| %.2f deg, |pitch err| %.2f deg, stick on %d%%, direction flips %d, "
                                "head moved %.1f mm/frame (%d frames)",
                                sum_ey / n, sum_ep / n, 100 * active / n, flips, 1000.0 * sum_head / n, n);
                            Log("follow axes: Kat's up tilted %.0f deg from world up (max %.0f); stick x -> turn %.0f pitch %.0f, "
                                "stick y -> pitch %.0f turn %.0f deg/s per unit; levitation camera %d%%",
                                tilt_sum / n, tilt_max, sxx > 1e-3 ? sx_yaw / sxx : 0.0, sxx > 1e-3 ? sx_pitch / sxx : 0.0,
                                syy > 1e-3 ? sy_pitch / syy : 0.0, syy > 1e-3 ? sy_yaw / syy : 0.0, 100 * lev_frames / n);
                            n = active = flips = lev_frames = 0;
                            sum_ey = sum_ep = sum_head = 0;
                            sxx = sx_yaw = sx_pitch = syy = sy_pitch = sy_yaw = tilt_sum = tilt_max = 0;
                        }
                    }
                    g.stick_time.store(std::chrono::steady_clock::now().time_since_epoch().count());
                }
            }
            if (!g.was_scene &&
                std::chrono::duration<double>(std::chrono::steady_clock::now() - g.ui_since).count() >= 1.0) {
                g.recenter_pending = true; // back in 3D after a menu / movie / loading screen of a second or more
                g.up_valid = false;
            }
        } else if (g.was_scene) {
            g.ui_since = std::chrono::steady_clock::now();
        }
        g.was_scene = scene;
        g.render_valid = false;
    }
}

void SubmitFrame(VkSemaphore semaphore, u64 tick) {
    if (g.pending.width == 0) {
        return;
    }
    std::scoped_lock lock{g.publish_mutex};
    const u64 serial = g.published.serial + 1;
    g.published = g.pending;
    g.published.semaphore = semaphore;
    g.published.tick = tick;
    if (g.published.set) { // the set's last use (the graveyard waits for it)
        g.published.set->semaphore = semaphore;
        g.published.set->last_tick = tick;
    }
    g.published.serial = serial;
    g.pending = {};
    g.publish_cv.notify_all();
}

void DumpConstants(u64 stage_hash, u32 slot, const void* data, u64 size) {
    static std::mutex mu;
    static FILE* out = nullptr;
    static int frames_left = 0;
    static u64 written = 0;
    static std::chrono::steady_clock::time_point last_check{};
    static std::vector<u64> seen;
    std::scoped_lock lock{mu};
    const auto now = std::chrono::steady_clock::now();
    if (!out && now - last_check > std::chrono::milliseconds(200) && !DevPath("").empty()) {
        last_check = now;
        if (std::remove(DevPath("dumpcb.flag").c_str()) == 0) {
            out = std::fopen(DevPath("cb_dump.txt").c_str(), "w");
            frames_left = 2;
            written = 0;
            seen.clear();
            g.dump_frames.store(g.record_count.load() + 2);
        }
    }
    if (!out) {
        return;
    }
    if (g.record_count.load() >= g.dump_frames.load() || written > (24u << 20)) {
        std::fclose(out);
        out = nullptr;
        return;
    }
    if (size < 32 || !data) {
        return;
    }
    const u64 bytes = std::min<u64>(size, 2048) & ~u64(3);
    const auto* w = static_cast<const u32*>(data);
    u64 h = 1469598103934665603ull ^ stage_hash;
    for (u64 i = 0; i < bytes / 4; ++i) {
        h = (h ^ w[i]) * 1099511628211ull;
    }
    if (std::find(seen.begin(), seen.end(), h) != seen.end()) {
        return;
    }
    seen.push_back(h);
    written += std::fprintf(out, "frame %llu stage %016llx slot %u size %llu:\n", (unsigned long long)g.record_count.load(),
                            (unsigned long long)stage_hash, slot, (unsigned long long)size);
    for (u64 i = 0; i < bytes / 4; ++i) {
        float f;
        std::memcpy(&f, &w[i], 4);
        written += std::fprintf(out, "%s%.6g", (i % 8) ? " " : (i ? "\n" : ""), double(f));
    }
    written += std::fprintf(out, "\n");
}

// The HUD canvas is the game's output size: 1920x1080 stock, 2560x1440 / 3840x2160 with the resolution mods (at 4K there
// is no 1920x1080 target at all, so the old fixed-size test never scaled the HUD: user report 2026-11-20). Any 16:9 target
// of 1280 or wider; the 480x270 blur targets are excluded.
bool UiCanvas(u32 width, u32 height) {
    return width >= 1280 && height > 0 && std::abs(float(width) / float(height) - 16.f / 9.f) < 0.02f;
}

void NoteDraw(u32 width, u32 height, bool depth, bool on, u64 vs_hash) {
    static const bool enabled = std::getenv("HARNESS_DRAWSTATS") != nullptr;
    if (!enabled) {
        return;
    }
    static std::mutex mutex;
    static std::map<std::tuple<u32, u32, bool, bool>, u32> counts;
    static std::map<u64, u32> vs_counts; // vertex shaders of the no-depth draws into the HUD canvas size
    static auto since = std::chrono::steady_clock::now();
    std::scoped_lock lock{mutex};
    ++counts[{width, height, depth, on}];
    if (UiCanvas(width, height) && !depth) {
        ++vs_counts[vs_hash];
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - since >= std::chrono::seconds(4)) {
        since = now;
        std::string line = "draw stats:";
        for (const auto& [key, n] : counts) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), " [%ux%u d%d on%d: %u]", std::get<0>(key), std::get<1>(key),
                          int(std::get<2>(key)), int(std::get<3>(key)), n);
            line += buf;
        }
        Log("%s", line.c_str());
        std::string vs = "vs of HUD-canvas draws (no depth):";
        for (const auto& [hash, n] : vs_counts) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), " %08x:%u", u32(hash), n);
            vs += buf;
        }
        Log("%s", vs.c_str());
        counts.clear();
        vs_counts.clear();
    }
}

// Development (flag file C:\temp\harness\passlog.flag): one frame's draws and dispatches in order, with their shader
// hashes and render target sizes (the way to find the post-process passes: TAA resolve, motion blur, depth of field).
void PassLog(char kind, u64 a, u64 b, u32 w, u32 h, u32 mrt, bool depth) {
    static std::atomic<int> left{0};
    static std::atomic<long long> last_check{0};
    if (left.load(std::memory_order_relaxed) <= 0) {
        const long long now = std::chrono::steady_clock::now().time_since_epoch().count();
        if (now - last_check.load() < 300'000'000LL || DevPath("").empty()) {
            return;
        }
        last_check = now;
        if (std::remove(DevPath("passlog.flag").c_str()) != 0) {
            return;
        }
        left = 6000;
        Log("PASSLOG begin");
    }
    if (left.fetch_sub(1) <= 0) {
        return;
    }
    if (kind == 'd') {
        Log("PASS d vs %08x ps %08x rt %ux%u mrt %u depth %d", u32(a), u32(b), w, h, mrt, int(depth));
    } else {
        Log("PASS c cs %08x groups %ux%u", u32(a), w, h);
    }
}

// Development (file C:\temp\harness\skip.txt, re-read every second; hex hashes separated by spaces, "ps:" / "cs:" /
// "vs:" prefixes): draws and dispatches with those shaders are not run. Finds what each post-process pass does.
bool SkipPass(char kind, u64 hash) {
    static const bool dev = !DevPath("").empty(); // called for every draw: nothing to do here without GR2_VR_DEV=1
    if (dev) {
        static std::mutex mutex;
        static std::vector<std::pair<char, u32>> list;
        static long long last = 0;
        const long long now = std::chrono::steady_clock::now().time_since_epoch().count();
        std::scoped_lock lock{mutex};
        if (now - last > 1'000'000'000LL) {
            last = now;
            list.clear();
            if (FILE* f = std::fopen(DevPath("skip.txt").c_str(), "r")) {
                char word[64];
                while (std::fscanf(f, "%63s", word) == 1) {
                    if (word[2] == ':') {
                        list.push_back({word[0], u32(std::strtoul(word + 3, nullptr, 16))});
                    }
                }
                std::fclose(f);
            }
        }
        for (const auto& [k, h] : list) {
            if (k == kind && h == u32(hash)) {
                return true;
            }
        }
    }
    // GR2_VR_SKIP (same words as skip.txt): passes left out of 3D gameplay frames in VR, e.g. the game's motion blur, which
    // the head camera's own movement would otherwise trigger at every head turn. Menus, movies and comics keep everything.
    static const std::vector<std::pair<char, u32>> vr_list = [] {
        std::vector<std::pair<char, u32>> out;
        if (const char* e = std::getenv("GR2_VR_SKIP")) {
            std::string text(e);
            for (char& c : text) {
                if (c == ',' || c == ';') {
                    c = ' ';
                }
            }
            size_t pos = 0;
            while (pos < text.size()) {
                const size_t end = std::min(text.find(' ', pos), text.size());
                const std::string word = text.substr(pos, end - pos);
                if (word.size() > 3 && word[2] == ':') {
                    out.push_back({word[0], u32(std::strtoul(word.c_str() + 3, nullptr, 16))});
                }
                pos = end + 1;
            }
            Log("passes left out of 3D frames (GR2_VR_SKIP): %zu", out.size());
        }
        // The game's camera motion blur (full-screen pass, PS f696fe23, found 2026-11-29 by skipping each post pass during a
        // right-stick turn: the deck planks stay sharp, still frames are unchanged). With the head camera every head turn is a
        // camera turn, so it smeared the picture whenever the player looked around. Off in VR unless GR2_VR_MOTION_BLUR=1.
        const char* mb = std::getenv("GR2_VR_MOTION_BLUR");
        if (std::getenv("GR2_VR") && (!mb || mb[0] != '1')) {
            out.push_back({'p', 0xf696fe23u});
            Log("the game's motion blur is off in 3D frames (GR2_VR_MOTION_BLUR=1 keeps it)");
        }
        return out;
    }();
    if (!vr_list.empty() && g.running && g.was_scene.load(std::memory_order_relaxed)) {
        for (const auto& [k, h] : vr_list) {
            if (k == kind && h == u32(hash)) {
                return true;
            }
        }
    }
    return false;
}

} // namespace Vulkan::Vr

// The pad code (runtime_pad.c) adds this to the right stick every sample. GR2_VR_STICK_CONST="x,y" (development) gives a
// constant deflection to measure the camera's response; the loop's output (g.stick_*) goes stale after 250 ms.
extern "C" void gr2vr_stick(float user_x, float user_y, float* x, float* y) {
    using namespace Vulkan::Vr;
    g.user_x.store(user_x);
    g.user_y.store(user_y);
    static const bool dev = std::getenv("GR2_VR_STICK_CONST") != nullptr;
    if (dev) {
        // development: C:\temp\harness\stick.txt holds "x,y" (re-read every 200 ms; missing or unparsable: no input)
        static auto last = std::chrono::steady_clock::time_point{};
        static float cx = 0, cy = 0;
        const auto now = std::chrono::steady_clock::now();
        if (now - last > std::chrono::milliseconds(200)) {
            last = now;
            cx = cy = 0;
            if (FILE* f = std::fopen(DevPath("stick.txt").c_str(), "r")) {
                if (std::fscanf(f, "%f,%f", &cx, &cy) != 2) {
                    cx = cy = 0;
                }
                std::fclose(f);
            }
        }
        g.user_x.store(cx);
        g.user_y.store(cy);
        // the dev input stands in for the player's stick: it is added to the loop's output below
        const auto age_dev = std::chrono::steady_clock::now().time_since_epoch().count() - g.stick_time.load();
        const bool fresh = age_dev < 250'000'000LL && g.stick_time.load() != 0;
        *x = cx + (fresh ? g.stick_x.load() : 0.f);
        *y = cy + (fresh ? g.stick_y.load() : 0.f);
        return;
    }
    // The loop's output, only while it is fresh (a stalled game or a menu must not leave the stick deflected). The head
    // camera never touches the stick: the player's own right stick is the game's camera, as in the flat game.
    const auto age = std::chrono::steady_clock::now().time_since_epoch().count() - g.stick_time.load();
    if (!HeadMode() && age < 250'000'000LL && g.stick_time.load() != 0) {
        *x = g.stick_x.load();
        *y = g.stick_y.load();
    } else {
        *x = *y = 0;
    }
}

// The pad code (runtime_pad.c) hands every sample's buttons here: L3+R3 held together for 0.75 s, or the recentre key (F8),
// recentre the view (the headset's present heading becomes "straight ahead" for the game's camera).
extern "C" void gr2vr_buttons(uint32_t buttons, int recenter_key) {
    using namespace Vulkan::Vr;
    using clock = std::chrono::steady_clock;
    constexpr uint32_t kL3 = 0x2, kR3 = 0x4;
    static clock::time_point since{};
    static bool held = false, fired = false, key_was = false;
    const auto now = clock::now();
    const char* why = nullptr;
    if (recenter_key && !key_was) {
        why = "F8";
    }
    key_was = recenter_key != 0;
    if ((buttons & (kL3 | kR3)) == (kL3 | kR3)) {
        if (!held) {
            held = true;
            fired = false;
            since = now;
        } else if (!fired && now - since >= std::chrono::milliseconds(750)) {
            fired = true;
            why = "L3+R3";
        }
    } else {
        held = false;
    }
    if (why && g.running) {
        g.recenter_at.store(now.time_since_epoch().count());
        Log("recentre: %s", why);
    }
}

namespace Vulkan::Vr {

const std::vector<u32>& UiHashes();

float UiScale(u64 vs_hash, u32 target_width, u32 target_height) {
    // The HUD is drawn into its own 1920x1080 canvas (no depth). Found with the pass log and the skip tool (2026-11-12):
    // 591e6b63 = the gravity gauge (rings, eye), 13c2ea85 = the health bar outline (both found 2026-11-26 with skip.txt);
    // 7ff3ec61 = the generic UI shader (text, markers, panels); 239eaa3a = UI panels too (speech bubbles: 11 draws a frame with
    // the UI pixel shader bf81268f; 2026-11-20), but it also draws full-canvas composites, so the shader epilogue keeps
    // full-canvas vertices in place (EmitVrUi). a4468099 and d77886dc are composites / effects: NOT in the default list. The UI draws
    // are made smaller around the canvas centre so the HUD stays inside the part of the picture the headset shows.
    //   GR2_VR_UI_SCALE: a number (0.2..1, fixed) or "auto" (default): fits the HUD into what the headset shows right now
    //                    (from the layer zoom), times GR2_VR_UI_MARGIN (default 0.92).
    //   GR2_VR_UI_VS:    comma separated hex hashes of the UI vertex shaders.
    // Only draws into the HUD canvas count (see UiCanvas): the same vertex shader also draws the small (480x270) blur
    // targets, which must keep their layout.
    static const bool automatic = [] {
        const char* e = std::getenv("GR2_VR_UI_SCALE");
        return !e || !std::strcmp(e, "auto");
    }();
    static const float fixed = [] {
        const char* e = std::getenv("GR2_VR_UI_SCALE");
        return (e && std::strcmp(e, "auto")) ? std::clamp(float(std::atof(e)), 0.2f, 1.f) : 1.f;
    }();
    static const float margin = [] {
        const char* e = std::getenv("GR2_VR_UI_MARGIN");
        return e ? std::clamp(float(std::atof(e)), 0.3f, 1.f) : 0.92f;
    }();
    const std::vector<u32>& hashes = UiHashes();
    // only in 3D gameplay frames (menus and movies use the flat floating screen, which shows the whole picture)
    if (!g.running || !g.was_scene || !UiCanvas(target_width, target_height)) {
        return 0.f;
    }
    const float scale = automatic ? g.ui_fit.load() * margin : fixed;
    if (scale >= 0.999f) {
        return 0.f;
    }
    for (const u32 h : hashes) {
        if (h == u32(vs_hash)) {
            return std::max(scale, 0.2f);
        }
    }
    return 0.f;
}

// The UI vertex shaders (GR2_VR_UI_VS, comma separated hex hashes).
const std::vector<u32>& UiHashes() {
    static const std::vector<u32> hashes = [] {
        std::vector<u32> out;
        const char* e = std::getenv("GR2_VR_UI_VS");
        std::string list = e ? e : "7ff3ec61,239eaa3a,591e6b63,13c2ea85";
        size_t pos = 0;
        while (pos < list.size()) {
            const size_t end = list.find(',', pos);
            const std::string item = list.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            if (!item.empty()) {
                out.push_back(u32(std::strtoul(item.c_str(), nullptr, 16)));
            }
            if (end == std::string::npos) {
                break;
            }
            pos = end + 1;
        }
        return out;
    }();
    return hashes;
}

// A UI draw into the HUD canvas in a 3D gameplay frame (what UiScale and UiTransform act on). glow: also the small 16:9
// targets (480x270) the same UI shaders redraw HUD elements into for the HUD's glow (blurred, then composited): moved
// HUD elements need their glow moved too, or it stays behind as a ghost (seen 2026-11-26 around the gravity gauge).
bool UiDraw(u64 vs_hash, u32 target_width, u32 target_height, bool glow) {
    const bool small16x9 = target_width >= 320 && target_width < 1280 && target_height > 0 &&
                           std::abs(float(target_width) / float(target_height) - 16.f / 9.f) < 0.02f;
    if (!g.running || !g.was_scene || !(UiCanvas(target_width, target_height) || (glow && small16x9))) {
        return false;
    }
    for (const u32 h : UiHashes()) {
        if (h == u32(vs_hash)) {
            return true;
        }
    }
    return false;
}

void SetSceneActive(bool active) {
    g.scene_active.store(active, std::memory_order_relaxed); // informational: called several times per frame
}


#ifdef _WIN32
// ---- Wider game FOV (GR2_VR_FOV = factor k >= 1; 1 = the game's own) ----
// Verified by tracing (PLAN.md 2026-11-12): the game's logical camera (P in rows at camera+0xa0) is copied to a staging camera
// and from there to the per-frame cameras that build every VS constant buffer, the lighting constants and the culling
// data, so scaling P00 and P11 by 1/k at that copy widens the render AND the culling together. Two guest loads
// (vmovaps xmm4,[rax+0xa0] at image+0x102230c and vmovaps xmm2,[rax+0xb0] at +0x102231c) are replaced by a jump to a stub
// that does the same load and multiplies the register by (1/k,1,1,1) / (1,1/k,1,1) kept in memory. The code is only patched
// when both signatures match the game version this was traced on.
uintptr_t g_guest_image = 0;
uint64_t g_guest_image_size = 0;
float* g_fov_cells = nullptr; // 8 floats: (1/k,1,1,1), (1,1/k,1,1)
float* g_fov_obs = nullptr;   // 8 floats: the game's own P rows 0 and 1 as last copied (written by the stubs)
volatile uintptr_t* g_cam_ptrs = nullptr; // [0] the logical camera (rax), [1] the staging owner (rbx) of the last copy

// DEV (GR2_VR_CAMDUMP=1): C:\temp\harness\camdump.flag -> appends the logical camera, the staging camera and the scene
// constants of this frame to C:\temp\harness\camdump.txt (the flag's text is written as a label).
void CamDump(const float* c) {
    static const bool on = std::getenv("GR2_VR_CAMDUMP") != nullptr;
    static int frames = 0;
    if (!on || !g_cam_ptrs || ++frames % 15 != 0 || DevPath("").empty()) {
        return;
    }
    FILE* flag = std::fopen(DevPath("camdump.flag").c_str(), "rb");
    if (!flag) {
        return;
    }
    char label[128]{};
    if (!std::fgets(label, sizeof(label), flag)) {
        label[0] = 0;
    }
    std::fclose(flag);
    std::remove(DevPath("camdump.flag").c_str());
    FILE* out = std::fopen(DevPath("camdump.txt").c_str(), "a");
    if (!out) {
        return;
    }
    const uintptr_t cam = g_cam_ptrs[0], owner = g_cam_ptrs[1];
    std::fprintf(out, "=== %s cam %llx owner %llx\n", label, (unsigned long long)cam, (unsigned long long)owner);
    const auto rows = [&](const char* name, const float* f, int n) {
        for (int i = 0; i < n; i += 4) {
            std::fprintf(out, "%s +%03x: %12.5f %12.5f %12.5f %12.5f\n", name, i * 4, f[i], f[i + 1], f[i + 2], f[i + 3]);
        }
    };
    MEMORY_BASIC_INFORMATION mbi{};
    if (cam && VirtualQuery(reinterpret_cast<void*>(cam), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
        rows("L", reinterpret_cast<const float*>(cam), 0x300 / 4);
    }
    if (owner && VirtualQuery(reinterpret_cast<void*>(owner + 0xc6a0), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
        rows("S", reinterpret_cast<const float*>(owner + 0xc6a0), 0x1f0 / 4);
    }
    rows("C", c, 88);
    std::fclose(out);
}
// FOV settings (GR2_VR_FOV = factor or "auto", GR2_VR_FOV_LOCK = 1 default / 0)
float g_fov_k = 1.f;          // the user's factor: target vertical FOV = the game's usual 49.8 deg widened by k
bool g_fov_auto = false;      // "auto": target = the headset's own vertical FOV (picture shown 1:1, zoom 1)
bool g_fov_lock = true;       // hold the rendered FOV at the target whatever the game's camera does
// Levitation (GR2_VR_FOV_LEVITATE = "auto" default, a factor like GR2_VR_FOV, or "same"): the game has its own levitation /
// flight camera with a narrower FOV (~37 deg against ~51 deg walking, seen in the 2026-11-21 log), so that state gets its
// own target. "auto" = the headset's vertical FOV: shown 1:1, the most world the headset can show and no magnification.
bool g_fov_lev_auto = true;
float g_fov_lev_k = 0.f;      // > 0: factor; 0 with !auto = "same" as walking

void SetGuestImage(uintptr_t image, u64 size) {
    g_guest_image = image;
    g_guest_image_size = size;
    // The guest has not started yet (the runtime calls this right after mapping it), so patching its code is race free.
    const char* vr = std::getenv("GR2_VR");
    if (vr && vr[0] == '1') {
        if (const char* l = std::getenv("GR2_VR_FOV_LOCK")) {
            g_fov_lock = l[0] != '0';
        }
        if (const char* e = std::getenv("GR2_VR_FOV")) {
            g_fov_auto = !std::strcmp(e, "auto");
            g_fov_k = g_fov_auto ? 1.f : std::clamp(float(std::atof(e)), 1.f, 2.5f);
            if (const char* l = std::getenv("GR2_VR_FOV_LEVITATE")) {
                g_fov_lev_auto = !std::strcmp(l, "auto");
                g_fov_lev_k = (g_fov_lev_auto || !std::strcmp(l, "same")) ? 0.f : std::clamp(float(std::atof(l)), 1.f, 2.5f);
            }
            // auto needs the lock (the factor depends on the headset, known only once the session runs)
            if (g_fov_auto) {
                g_fov_lock = true;
            }
            if (g_fov_lock || g_fov_k > 1.001f) {
                InstallWiderFov(g_fov_k);
            }
        }
        if (const char* m = std::getenv("GR2_VR_CAMERA"); m && !std::strcmp(m, "head")) {
            InstallHeadCamera();
        } else {
            Log("camera: the head steers the game's camera through the right stick (camera_mode \"stick\")");
        }
    }
}

// Once per presented frame (scene = a 3D frame with the main camera). The game changes its own camera FOV a lot (seen
// 2026-11-14 on the user's headset: rendered vertical FOV from ~30 to ~75 deg with fov_scale 1.5, close camera shots
// being the narrow ones); the auto zoom then magnified the picture up to 3.3x to fill the headset, and a magnified
// picture turns faster than the head (every head degree shows as `zoom` degrees of world): the "amplified head motion".
// The lock makes the widening factor follow the game: k = target tan / the game's own tan, so the picture is always
// rendered at the same FOV and the zoom stays constant (1 with "auto"). Menus / flat frames get the plain factor back.
void FovLockFrame(bool scene) {
    if (!g_fov_cells || !g_fov_lock) {
        return;
    }
    float k = g_fov_k;
    static float logged_k = 0.f;
    static auto logged_at = std::chrono::steady_clock::now();
    static bool levitating = false;
    static float smooth_target = 0.f;
    static auto last_call = std::chrono::steady_clock::now();
    const auto call_now = std::chrono::steady_clock::now();
    const float dt = std::min(0.1f, std::chrono::duration<float>(call_now - last_call).count());
    last_call = call_now;
    float game_tan = 0.f, target = 0.f;
    bool lev_changed = false;
    if (scene) {
        const float p11 = std::abs(g_fov_obs[5]); // row 1, column 1
        game_tan = p11 > 0.f ? 1.f / p11 : 0.f;
        if (std::isfinite(game_tan) && game_tan > 0.05f && game_tan < 3.f) {
            // the game's own FOV: ~37 deg levitating / flying, ~51 deg on foot; hysteresis so it does not flicker at 45
            const bool was = levitating;
            if (!levitating && game_tan < 0.4006f) { // 43.7 deg
                levitating = true;
            } else if (levitating && game_tan > 0.4279f) { // 46.3 deg
                levitating = false;
            }
            lev_changed = was != levitating;
        }
        g.levitating.store(levitating);
        const float hy = g.hs_tan_y.load();
        const float walk = g_fov_auto ? hy : 0.46418f * g_fov_k; // tan(49.8 deg / 2) * k
        const float lev = g_fov_lev_auto ? hy : (g_fov_lev_k > 0.f ? 0.46418f * g_fov_lev_k : walk);
        const float want = levitating && lev > 0.1f ? lev : walk;
        // glide between the two targets over ~0.3 s (no jump of the picture size when the game switches cameras)
        smooth_target = smooth_target <= 0.f ? want : smooth_target + (want - smooth_target) * std::min(1.f, dt / 0.3f);
        target = smooth_target;
        if (std::isfinite(game_tan) && game_tan > 0.05f && game_tan < 3.f && target > 0.1f) {
            k = std::clamp(target / game_tan, 0.5f, 4.f);
        }
    }
    const float inv = 1.f / k;
    g_fov_cells[0] = inv;
    g_fov_cells[5] = inv;
    const auto now = std::chrono::steady_clock::now();
    static bool scene_logged = false;
    if (lev_changed) {
        Log("fov lock: %s camera (game %.1f deg)", levitating ? "levitation" : "walking", 2.f * std::atan(game_tan) * 57.29578f);
    }
    if ((scene && !scene_logged && game_tan > 0.f) ||
        (Verbose() && std::abs(k - logged_k) > 0.05f * logged_k && now - logged_at > std::chrono::seconds(2))) {
        scene_logged = scene_logged || (scene && game_tan > 0.f);
        logged_k = k;
        logged_at = now;
        Log("fov lock: game tan_y %.3f (%.1f deg), target %.3f (%.1f deg) -> factor %.2f%s", game_tan,
            2.f * std::atan(game_tan) * 57.29578f, target, 2.f * std::atan(target) * 57.29578f, k,
            scene ? (levitating ? " (levitation)" : "") : " (flat frames: plain factor)");
    }
}

bool InstallWiderFov(float k) {
    if ((k <= 1.001f && !g_fov_lock) || !g_guest_image || g_guest_image_size < 0x1030000) {
        return false;
    }
    struct Site {
        u64 offset;
        u8 load[8];
        u8 mul[4]; // VEX prefix bytes, opcode, modrm of vmulps xmmN, xmmN, [rip+disp32]
        u8 store[4]; // vmovaps [rip+disp32], xmmN (records the game's own row for the FOV lock)
    };
    const Site sites[2] = {
        {0x102230c, {0xc5, 0xf8, 0x28, 0xa0, 0xa0, 0x00, 0x00, 0x00}, {0xc5, 0xd8, 0x59, 0x25}, {0xc5, 0xf8, 0x29, 0x25}}, // xmm4 = P row 0
        {0x102231c, {0xc5, 0xf8, 0x28, 0x90, 0xb0, 0x00, 0x00, 0x00}, {0xc5, 0xe8, 0x59, 0x15}, {0xc5, 0xf8, 0x29, 0x15}}, // xmm2 = P row 1
    };
    for (const auto& site : sites) {
        if (std::memcmp(reinterpret_cast<const void*>(g_guest_image + site.offset), site.load, 8) != 0) {
            Log("wider FOV: code signature mismatch at image+0x%llx (other game version?): not applied", (unsigned long long)site.offset);
            return false;
        }
    }
    // One page for stubs and the factor cells, within +-2 GB of the image so rel32 reaches.
    u8* page = nullptr;
    for (uintptr_t hint = g_guest_image + g_guest_image_size + 0x100000; hint < g_guest_image + 0x70000000 && !page; hint += 0x100000) {
        page = static_cast<u8*>(VirtualAlloc(reinterpret_cast<void*>(hint), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    }
    if (!page) {
        Log("wider FOV: no memory near the game code for the stub: not applied");
        return false;
    }
    float* cells = reinterpret_cast<float*>(page + 0x100);
    float* obs = reinterpret_cast<float*>(page + 0x200); // 16-byte aligned (vmovaps)
    const float inv = 1.f / k;
    const float values[8] = {inv, 1.f, 1.f, 1.f, 1.f, inv, 1.f, 1.f};
    std::memcpy(cells, values, sizeof(values));
    std::memset(obs, 0, 8 * sizeof(float));
    for (int i = 0; i < 2; ++i) {
        const Site& site = sites[i];
        u8* stub = page + i * 0x40;
        u8* at = stub;
        std::memcpy(at, site.load, 8);
        at += 8;
        std::memcpy(at, site.store, 4);
        at += 4;
        const int32_t obs_disp = int32_t(reinterpret_cast<u8*>(obs + i * 4) - (at + 4));
        std::memcpy(at, &obs_disp, 4);
        at += 4;
        std::memcpy(at, site.mul, 4);
        at += 4;
        const int32_t disp = int32_t(reinterpret_cast<u8*>(cells + i * 4) - (at + 4));
        std::memcpy(at, &disp, 4);
        at += 4;
        if (i == 0) {
            // remember the logical camera (rax) and the staging owner (rbx; staging camera at rbx+0xc6a0)
            const u8 movs[2][3] = {{0x48, 0x89, 0x05}, {0x48, 0x89, 0x1d}}; // mov [rip+d], rax / rbx
            for (int r = 0; r < 2; ++r) {
                std::memcpy(at, movs[r], 3);
                at += 3;
                const int32_t d = int32_t((page + 0x280 + 8 * r) - (at + 4));
                std::memcpy(at, &d, 4);
                at += 4;
            }
        }
        *at++ = 0xe9; // jmp back after the replaced instruction
        const int32_t back = int32_t(reinterpret_cast<u8*>(g_guest_image + site.offset + 8) - (at + 4));
        std::memcpy(at, &back, 4);
    }
    // Replace each 8-byte instruction by "jmp stub" + 3 nops with a single aligned 8-byte store.
    for (int i = 0; i < 2; ++i) {
        u8* code = reinterpret_cast<u8*>(g_guest_image + sites[i].offset);
        u8 bytes[8] = {0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
        const int32_t rel = int32_t((page + i * 0x40) - (code + 5));
        std::memcpy(bytes + 1, &rel, 4);
        DWORD old = 0;
        if (!VirtualProtect(code, 8, PAGE_EXECUTE_READWRITE, &old)) {
            Log("wider FOV: cannot unprotect the code: not applied");
            return false;
        }
        unsigned long long word;
        std::memcpy(&word, bytes, 8);
        if ((reinterpret_cast<uintptr_t>(code) & 63) <= 56) {
            InterlockedExchange64(reinterpret_cast<volatile LONG64*>(code), static_cast<LONG64>(word));
        } else {
            std::memcpy(code, bytes, 8);
        }
        VirtualProtect(code, 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), code, 8);
    }
    g_cam_ptrs = reinterpret_cast<volatile uintptr_t*>(page + 0x280);
    g_fov_obs = obs;
    g_fov_cells = cells;
    if (g_fov_auto) {
        Log("wider FOV: auto, the game camera is rendered at the headset's own vertical FOV (lock on)");
    } else {
        Log("wider FOV: game camera FOV widened by factor %.2f (vertical %.1f -> about %.1f degrees at the usual 49.8)%s", k, 49.8f,
            2.f * std::atan(std::tan(49.8f * 0.5f / 57.29578f) * k) * 57.29578f,
            g_fov_lock ? "; lock on: held at that FOV whatever the game's camera does" : "");
    }
    return true;
}

// ---- Head camera (GR2_VR_CAMERA=head) ----
// The game copies its logical camera (rax) into the staging camera (rbx+0xc6a0) at image+0x102230c..0x10223ab; everything the
// renderer uses is derived from that staging copy afterwards: the inverse view, view-projection, position and forward
// vectors, the previous frame's camera (TAA / motion vectors), the culling frustum and, later, the per-draw constant
// buffers and the lighting constants (traced 2026-11-12; the FOV hook at the same copy widened render AND culling). So the
// head is applied there, once, to the view matrix: every pass sees the same camera (the 2026-11-02 clip-space transform
// only moved depth-tested draws, which left post effects and lighting on the old camera). The game's own logical camera
// (and so Kat's controls, aiming and the camera's own logic) is never modified.
// Logical camera layout (dumps 2026-11-25): +0x20..+0x5f view matrix M (row vectors: p_view = p * M, columns 0..2 = the
// camera's right / up / back axes, row 3 = translation), +0x60..+0x9f its inverse (row 3 = position), +0xa0 P, +0x130 the
// look-at target (the point the game's camera orbits around = Kat, ~3.7 units ahead), +0x140 the camera's up reference.
// The 5-byte "vmovaps xmm1,[rax+0x20]" at +0x1022371 becomes a jump to a stub (headcam.s, assembled with GNU as) that
// writes M' = M * X to the staging camera, X being a 4x4 the headset thread publishes every frame (HeadCamPublish), and
// records the rotation rows it wrote with X's serial number in a 16-entry ring, so the frame the headset gets can be
// matched to the head pose it was rendered with (layer pose = that pose: the compositor then reprojects only the latency).
constexpr u8 kHeadStub[] = {
    0x48, 0x8d, 0x64, 0x24, 0x80, 0x9c, 0x51, 0x52, 0x48, 0x89, 0x05, 0x09, 0x03, 0x00, 0x00, 0x48, 0x8b, 0x0d, 0xf2, 0x02,
    0x00, 0x00, 0xc4, 0xe2, 0x79, 0x18, 0x48, 0x20, 0xc5, 0xf0, 0x59, 0x09, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x24, 0xc5, 0x38,
    0x59, 0x41, 0x10, 0xc4, 0xc1, 0x70, 0x58, 0xc8, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x28, 0xc5, 0x38, 0x59, 0x41, 0x20, 0xc4,
    0xc1, 0x70, 0x58, 0xc8, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x2c, 0xc5, 0x38, 0x59, 0x41, 0x30, 0xc4, 0xc1, 0x70, 0x58, 0xc8,
    0xc5, 0xf8, 0x29, 0x8b, 0xa0, 0xc6, 0x00, 0x00, 0xc4, 0xe2, 0x79, 0x18, 0x48, 0x30, 0xc5, 0xf0, 0x59, 0x09, 0xc4, 0x62,
    0x79, 0x18, 0x40, 0x34, 0xc5, 0x38, 0x59, 0x41, 0x10, 0xc4, 0xc1, 0x70, 0x58, 0xc8, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x38,
    0xc5, 0x38, 0x59, 0x41, 0x20, 0xc4, 0xc1, 0x70, 0x58, 0xc8, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x3c, 0xc5, 0x38, 0x59, 0x41,
    0x30, 0xc4, 0xc1, 0x70, 0x58, 0xc8, 0xc5, 0xf8, 0x29, 0x8b, 0xb0, 0xc6, 0x00, 0x00, 0xc4, 0xe2, 0x79, 0x18, 0x48, 0x40,
    0xc5, 0xf0, 0x59, 0x09, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x44, 0xc5, 0x38, 0x59, 0x41, 0x10, 0xc4, 0xc1, 0x70, 0x58, 0xc8,
    0xc4, 0x62, 0x79, 0x18, 0x40, 0x48, 0xc5, 0x38, 0x59, 0x41, 0x20, 0xc4, 0xc1, 0x70, 0x58, 0xc8, 0xc4, 0x62, 0x79, 0x18,
    0x40, 0x4c, 0xc5, 0x38, 0x59, 0x41, 0x30, 0xc4, 0xc1, 0x70, 0x58, 0xc8, 0xc5, 0xf8, 0x29, 0x8b, 0xc0, 0xc6, 0x00, 0x00,
    0xc4, 0xe2, 0x79, 0x18, 0x48, 0x50, 0xc5, 0xf0, 0x59, 0x09, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x54, 0xc5, 0x38, 0x59, 0x41,
    0x10, 0xc4, 0xc1, 0x70, 0x58, 0xc8, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x58, 0xc5, 0x38, 0x59, 0x41, 0x20, 0xc4, 0xc1, 0x70,
    0x58, 0xc8, 0xc4, 0x62, 0x79, 0x18, 0x40, 0x5c, 0xc5, 0x38, 0x59, 0x41, 0x30, 0xc4, 0xc1, 0x70, 0x58, 0xc8, 0xc5, 0xf8,
    0x29, 0x8b, 0xd0, 0xc6, 0x00, 0x00, 0x48, 0x8b, 0x51, 0x40, 0x52, 0x48, 0x8b, 0x15, 0xe6, 0x01, 0x00, 0x00, 0x48, 0xff,
    0xc2, 0x48, 0x89, 0x15, 0xdc, 0x01, 0x00, 0x00, 0x83, 0xe2, 0x0f, 0xc1, 0xe2, 0x06, 0x48, 0x8d, 0x0d, 0xbf, 0x04, 0x00,
    0x00, 0x48, 0x01, 0xd1, 0x5a, 0x48, 0x89, 0x11, 0xc5, 0xf8, 0x28, 0x8b, 0xa0, 0xc6, 0x00, 0x00, 0xc5, 0xf8, 0x29, 0x49,
    0x10, 0xc5, 0xf8, 0x28, 0x8b, 0xb0, 0xc6, 0x00, 0x00, 0xc5, 0xf8, 0x29, 0x49, 0x20, 0xc5, 0xf8, 0x28, 0x8b, 0xc0, 0xc6,
    0x00, 0x00, 0xc5, 0xf8, 0x29, 0x49, 0x30, 0xc4, 0x43, 0x79, 0x04, 0xe3, 0x93, 0x5a, 0x59, 0x9d, 0x48, 0x8d, 0xa4, 0x24,
    0x80, 0x00, 0x00, 0x00, 0xff, 0x25, 0x7a, 0x01, 0x00, 0x00,
};
static_assert(sizeof(kHeadStub) == 0x186, "headcam.s assembled size");
// Page layout (matches headcam.s): 0x300 jump-back address, 0x308 current X block, 0x310 copy counter, 0x318 logical camera,
// 0x400 four X blocks of 0x80 bytes (16 floats, then the serial at +0x40), 0x600 ring of 16 entries of 0x40 bytes (serial,
// then the three rotation rows written).
struct HeadCam {
    u8* page = nullptr;
    float pivot = 1.f;        // GR2_VR_HEAD_PIVOT: head turns orbit around the game's camera target (1) or turn in place (0)
    float pivot_pitch = 1.f;  // GR2_VR_HEAD_PIVOT_PITCH: the same for looking up / down
    float min_elev = -5.f;    // GR2_VR_HEAD_MIN_ELEV: the orbit never takes the camera lower than this (deg) under the target
    bool position = true;     // GR2_VR_HEAD_POS: head translation moves the camera (world_scale game units per metre)
    bool level = false;       // GR2_VR_HEAD_LEVEL: the game camera's own pitch is dropped (the horizon stays level)
    u64 serial = 0;           // the last X published
    struct Used {
        u64 serial = 0;
        Pose pose;            // the head pose (LOCAL space) the X was made from
        bool head = false;    // false: identity (no head applied)
        // for the world-locked HUD: the head's rotation and position in the game camera's axes (R' = R hc, camera moved
        // by t), the game's own projection tangents (the HUD is laid out for them) and the pivot distance
        float hc[9]{1, 0, 0, 0, 1, 0, 0, 0, 1};
        float t[3]{0, 0, 0};
        float tg[2]{0, 0};
        float dist = 0.f;
    };
    std::array<Used, 64> used; // by serial % 64 (written and read under g.head_mutex)
    // telemetry
    u64 matched = 0, unmatched = 0;
    float last_d = 0.f, last_elev = 0.f, last_orbit_pitch = 0.f, last_yaw = 0.f, last_pitch = 0.f;
};
HeadCam g_hc;
bool g_hud_world = true;  // GR2_VR_HUD=world (default with the head camera) / screen (fitted to the view, the older HUD)
float g_hud_scale = 1.f;  // GR2_VR_HUD_SCALE: panel size; 1 = the game's own frustum (markers exactly on their targets)
float g_hud_depth = 0.f;  // GR2_VR_HUD_DEPTH: panel depth in game units (0 = 6 x the pivot distance, 8..40)

bool InstallHeadCamera() {
    constexpr u64 kSite = 0x1022371, kBack = 0x10223ab;
    static const u8 expect[58] = {
        0xc5, 0xf8, 0x28, 0x48, 0x20, 0xc4, 0x43, 0x79, 0x04, 0xe3, 0x93, 0xc5, 0xf8, 0x29, 0x8b, 0xa0, 0xc6, 0x00, 0x00, 0xc5,
        0xf8, 0x28, 0x48, 0x30, 0xc5, 0xf8, 0x29, 0x8b, 0xb0, 0xc6, 0x00, 0x00, 0xc5, 0xf8, 0x28, 0x48, 0x40, 0xc5, 0xf8, 0x29,
        0x8b, 0xc0, 0xc6, 0x00, 0x00, 0xc5, 0xf8, 0x28, 0x48, 0x50, 0xc5, 0xf8, 0x29, 0x8b, 0xd0, 0xc6, 0x00, 0x00};
    if (!g_guest_image || g_guest_image_size < kBack + 16 ||
        std::memcmp(reinterpret_cast<const void*>(g_guest_image + kSite), expect, sizeof(expect)) != 0) {
        Log("head camera: code signature mismatch at image+0x%llx (other game version?): falling back to the right-stick camera",
            (unsigned long long)kSite);
        return false;
    }
    u8* page = nullptr;
    for (uintptr_t hint = g_guest_image + g_guest_image_size + 0x200000; hint < g_guest_image + 0x70000000 && !page; hint += 0x100000) {
        page = static_cast<u8*>(VirtualAlloc(reinterpret_cast<void*>(hint), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    }
    if (!page) {
        Log("head camera: no memory near the game code for the stub: falling back to the right-stick camera");
        return false;
    }
    std::memset(page, 0xcc, 0x300);
    std::memcpy(page, kHeadStub, sizeof(kHeadStub));
    std::memset(page + 0x300, 0, 0x1000 - 0x300);
    const u64 back = g_guest_image + kBack;
    std::memcpy(page + 0x300, &back, 8);
    for (int b = 0; b < 4; ++b) {
        float* x = reinterpret_cast<float*>(page + 0x400 + b * 0x80);
        for (int i = 0; i < 16; ++i) {
            x[i] = (i % 5 == 0) ? 1.f : 0.f;
        }
    }
    const u64 first = u64(reinterpret_cast<uintptr_t>(page + 0x400));
    std::memcpy(page + 0x308, &first, 8);
    FlushInstructionCache(GetCurrentProcess(), page, 0x300);
    // jmp rel32 over the 5-byte load (its 8-byte word does not cross a cache line: one store, and the guest is not running yet)
    u8* code = reinterpret_cast<u8*>(g_guest_image + kSite);
    u8 jmp[5] = {0xe9, 0, 0, 0, 0};
    const int32_t rel = int32_t(page - (code + 5));
    std::memcpy(jmp + 1, &rel, 4);
    DWORD old = 0;
    if (!VirtualProtect(code, 5, PAGE_EXECUTE_READWRITE, &old)) {
        Log("head camera: cannot unprotect the code: falling back to the right-stick camera");
        return false;
    }
    std::memcpy(code, jmp, 5);
    VirtualProtect(code, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), code, 5);
    g_hc.page = page;
    const auto env_f = [](const char* name, float def, float lo, float hi) {
        const char* e = std::getenv(name);
        return e ? std::clamp(float(std::atof(e)), lo, hi) : def;
    };
    g_hc.pivot = env_f("GR2_VR_HEAD_PIVOT", 1.f, 0.f, 1.f);
    g_hc.pivot_pitch = env_f("GR2_VR_HEAD_PIVOT_PITCH", 1.f, 0.f, 1.f);
    g_hc.min_elev = env_f("GR2_VR_HEAD_MIN_ELEV", -5.f, -60.f, 30.f);
    if (const char* e = std::getenv("GR2_VR_HEAD_POS")) {
        g_hc.position = e[0] != '0';
    }
    if (const char* e = std::getenv("GR2_VR_HEAD_LEVEL")) {
        g_hc.level = e[0] == '1';
    }
    if (const char* e = std::getenv("GR2_VR_HUD")) {
        g_hud_world = std::strcmp(e, "screen") != 0;
    }
    g_hud_scale = env_f("GR2_VR_HUD_SCALE", 1.f, 0.3f, 1.5f);
    g_hud_depth = env_f("GR2_VR_HUD_DEPTH", 0.f, 0.f, 200.f);
    Log("head camera: HUD %s", g_hud_world ? "in front of the game's camera (markers and the aim reticle on their targets)"
                                           : "fixed in the view and fitted (ui_scale)");
    g_head_mode.store(true);
    Log("head camera: ON (the head turns the view directly, orbit around the game's camera target %.2f / pitch %.2f, lowest "
        "%.0f deg under it, head position %s, game camera pitch %s); the right stick stays the player's",
        g_hc.pivot, g_hc.pivot_pitch, g_hc.min_elev, g_hc.position ? "on" : "off", g_hc.level ? "dropped" : "kept");
    return true;
}

// Headset thread, after each head update: X for the game's next copy of its camera (identity outside 3D gameplay).
void HeadCamPublish() {
    if (!g_hc.page) {
        return;
    }
    float X[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::scoped_lock lock{g.head_mutex};
    HeadCam::Used used;
    uintptr_t cam = *reinterpret_cast<volatile uintptr_t*>(g_hc.page + 0x318);
    {
        // The camera object is guest heap memory: check it is mapped and writable memory before reading it from this
        // thread (when the game hands over another object, and again every second).
        static uintptr_t checked = 0;
        static bool good = false;
        static auto at = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (cam != checked || now - at > std::chrono::seconds(1)) {
            checked = cam;
            at = now;
            MEMORY_BASIC_INFORMATION mbi{};
            good = cam && VirtualQuery(reinterpret_cast<void*>(cam), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT &&
                   (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mbi.Protect & PAGE_GUARD) &&
                   cam + 0x150 <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        }
        if (!good) {
            cam = 0;
        }
    }
    if (g.running && g.head_valid && g.ref_set && g.was_scene.load() && cam) {
        // Head relative to the recentre (yaw-only reference): rotation H and translation (metres) in the reference's axes
        // (OpenXR view axes: x right, y up, z back = the game camera's own right / up / back).
        float ref_m[9], head_m[9], ref_t[9], H[9];
        QuatToMat(g.ref.q, ref_m);
        QuatToMat(g.head.q, head_m);
        Transpose3(ref_m, ref_t);
        Mul3(ref_t, head_m, H);
        float dp[3] = {0, 0, 0};
        if (g_hc.position) {
            const float d[3] = {g.head.p[0] - g.ref.p[0], g.head.p[1] - g.ref.p[1], g.head.p[2] - g.ref.p[2]};
            for (int i = 0; i < 3; ++i) {
                dp[i] = (ref_t[i * 3] * d[0] + ref_t[i * 3 + 1] * d[1] + ref_t[i * 3 + 2] * d[2]) * g.world_scale;
            }
        }
        // The game camera now (read while the game may be writing it: a torn read only changes the pitch / pivot estimate a
        // little for one frame). R = the view's 3x3 (columns = right, up, back axes in world).
        const float* L = reinterpret_cast<const float*>(cam);
        float R[9], c[3], K[3], U[3];
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                R[i * 3 + j] = L[8 + i * 4 + j];
            }
            c[i] = L[36 + i];
            K[i] = L[76 + i];
            U[i] = L[80 + i];
        }
        const float b[3] = {R[2], R[5], R[8]}, f[3] = {-R[2], -R[5], -R[8]};
        bool ok = Finite3(R, 9) && Finite3(c, 3) && Finite3(K, 3) && Finite3(U, 3) && std::abs(Dot3(b, b) - 1.f) < 0.01f;
        if (ok) {
            const float nu = std::sqrt(Dot3(U, U));
            if (nu > 0.9f && nu < 1.1f) {
                for (float& x : U) {
                    x /= nu;
                }
            } else {
                U[0] = 0.f, U[1] = 1.f, U[2] = 0.f;
            }
            // Level frame: the camera's heading with Kat's up (the game's up reference) as up. G = R^T * Rl takes level-frame
            // vectors into the camera's own axes.
            float fl[3] = {f[0] - Dot3(f, U) * U[0], f[1] - Dot3(f, U) * U[1], f[2] - Dot3(f, U) * U[2]};
            const float nl = std::sqrt(Dot3(fl, fl));
            float G[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            if (nl > 0.05f) {
                for (float& x : fl) {
                    x /= nl;
                }
                const float bl[3] = {-fl[0], -fl[1], -fl[2]};
                const float rl[3] = {U[1] * bl[2] - U[2] * bl[1], U[2] * bl[0] - U[0] * bl[2], U[0] * bl[1] - U[1] * bl[0]};
                const float Rl[9] = {rl[0], U[0], bl[0], rl[1], U[1], bl[1], rl[2], U[2], bl[2]};
                float Rt[9];
                Transpose3(R, Rt);
                Mul3(Rt, Rl, G);
            }
            float Gt[9];
            Transpose3(G, Gt);
            // Head yaw / pitch (in the reference = level frame) for the orbit; the orientation uses the whole H (roll too).
            const float fh[3] = {-H[2], -H[5], -H[8]};
            const float yaw = std::atan2(-fh[0], -fh[2]);
            const float pitch = std::asin(std::clamp(fh[1], -1.f, 1.f));
            // Orbit around the game's camera target (Kat): its distance along the view, and the camera's elevation above it.
            float tk[3] = {K[0] - c[0], K[1] - c[1], K[2] - c[2]};
            float dist = Dot3(tk, f);
            const float off = std::sqrt(std::max(0.f, Dot3(tk, tk) - dist * dist));
            if (!(dist > 0.05f && dist < 60.f && off < 0.5f + 0.05f * dist)) {
                dist = 0.f; // no usable target (not on the view axis): turn in place
            }
            const float rad = 0.017453292f;
            const float elev0 = -std::asin(std::clamp(Dot3(f, U), -1.f, 1.f)); // camera above the target when looking down
            float orbit_pitch = g_hc.pivot_pitch * pitch;
            {
                // looking up swings the camera down under the target: not lower than min_elev (no ground clipping there)
                const float start = g_hc.level ? 0.f : elev0;
                const float hi = std::max(0.f, start - g_hc.min_elev * rad), lo = std::min(0.f, start - 85.f * rad);
                orbit_pitch = std::clamp(orbit_pitch, lo, hi);
            }
            const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(orbit_pitch), sp = std::sin(orbit_pitch);
            const float Ry[9] = {cy, 0, sy, 0, 1, 0, -sy, 0, cy};
            const float Rx[9] = {1, 0, 0, 0, cp, -sp, 0, sp, cp};
            float Ho[9], tmp[9], Hc[9], O[9];
            Mul3(Ry, Rx, Ho);
            if (g_hc.level) { // view = level frame * head: Hc = G H, orbit O = G Ho
                Mul3(G, H, Hc);
                Mul3(G, Ho, O);
            } else {          // view = level frame * head * (the game's own pitch): Hc = G H G^T, O = G Ho G^T
                Mul3(G, H, tmp);
                Mul3(tmp, Gt, Hc);
                Mul3(G, Ho, tmp);
                Mul3(tmp, Gt, O);
            }
            // Camera move in its own axes: orbit of the camera around the pivot point (pivot along the view), plus the head.
            const float kl[3] = {0.f, 0.f, -g_hc.pivot * dist};
            float t[3];
            for (int i = 0; i < 3; ++i) {
                const float ok_i = O[i * 3] * kl[0] + O[i * 3 + 1] * kl[1] + O[i * 3 + 2] * kl[2];
                const float gd = G[i * 3] * dp[0] + G[i * 3 + 1] * dp[1] + G[i * 3 + 2] * dp[2];
                t[i] = kl[i] - ok_i + gd;
            }
            for (int k = 0; k < 3; ++k) {
                for (int j = 0; j < 3; ++j) {
                    X[k * 4 + j] = Hc[k * 3 + j];
                }
                X[k * 4 + 3] = 0.f;
            }
            for (int j = 0; j < 3; ++j) {
                X[12 + j] = -(t[0] * Hc[j] + t[1] * Hc[3 + j] + t[2] * Hc[6 + j]);
            }
            X[15] = 1.f;
            ok = Finite3(X, 16);
            if (ok) {
                used.head = true;
                used.pose = g.head;
                std::memcpy(used.hc, Hc, sizeof(Hc));
                std::memcpy(used.t, t, sizeof(t));
                used.dist = dist;
                const float p00 = std::abs(L[40]), p11 = std::abs(L[45]); // the game's own P (the FOV hook widens only the copy)
                if (p00 > 0.1f && p11 > 0.1f && std::isfinite(p00) && std::isfinite(p11)) {
                    used.tg[0] = 1.f / p00;
                    used.tg[1] = 1.f / p11;
                }
                g_hc.last_d = dist;
                g_hc.last_elev = elev0 / rad;
                g_hc.last_orbit_pitch = orbit_pitch / rad;
                g_hc.last_yaw = yaw / rad;
                g_hc.last_pitch = pitch / rad;
            } else {
                for (int i = 0; i < 16; ++i) {
                    X[i] = (i % 5 == 0) ? 1.f : 0.f;
                }
            }
        }
    }
    const u64 serial = ++g_hc.serial;
    u8* block = g_hc.page + 0x400 + (serial % 4) * 0x80; // the stub reads another block (the one published before)
    std::memcpy(block, X, sizeof(X));
    std::memcpy(block + 0x40, &serial, 8);
    used.serial = serial;
    g_hc.used[serial % 64] = used;
    const u64 addr = u64(reinterpret_cast<uintptr_t>(block));
    InterlockedExchange64(reinterpret_cast<volatile LONG64*>(g_hc.page + 0x308), LONG64(addr));
}

// World-locked HUD (camera_mode "head", GR2_VR_HUD=world, the default there): the game lays out its HUD for its OWN camera
// (markers projected with it, the levitation reticle at its centre = where Kat aims), so the HUD canvas is shown as a
// panel in front of the game's camera, not of the head: each UI vertex (x, y) of the game's screen is the direction
// (x tan_x, y tan_y, -1) of the game camera (its own, un-widened projection), taken at a depth D (the panel), seen from the
// head camera (R' = R hc, moved by t) and projected with the rendered (widened) frustum. That is a 3x3 homography per
// frame. Fixed HUD parts (gauges, counters) then stay in front of the game camera and the head can look at them.
struct HudFrame {
    bool valid = false;
    float rows[12]{};
    float tg[2]{0.f, 0.f}; // last known game tangents (a frame rendered without the head keeps the panel in place)
    float dist = 0.f;
};
HudFrame g_hud;

void BuildHud(const HeadCam::Used* u, float tr_x, float tr_y) {
    static const float I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const bool head = u && u->head;
    const float* hc = head ? u->hc : I;
    const float zero[3] = {0, 0, 0};
    const float* t = head ? u->t : zero;
    if (head && u->tg[0] > 0.f && u->tg[1] > 0.f) {
        g_hud.tg[0] = u->tg[0];
        g_hud.tg[1] = u->tg[1];
        g_hud.dist = u->dist;
    }
    if (g_hud.tg[0] <= 0.f || tr_x <= 0.f || tr_y <= 0.f) {
        g_hud.valid = false;
        return;
    }
    // The camera orbits Kat, so the head camera also moves sideways: one panel depth is exact only for markers at that
    // depth. The levitation reticle and the objective markers point at far things, so the panel is far (6 x the pivot
    // distance, ~20 units): from 10 units to infinity they stay within ~5 deg at a 25 deg head turn; Kat's own prompts drift.
    const float D = g_hud_depth > 0.f ? g_hud_depth : (g_hud.dist > 0.f ? std::clamp(6.f * g_hud.dist, 8.f, 40.f) : 20.f);
    const float s = g_hud_scale;
    // point of the panel for (x, y, 1): p_g = B (x, y, 1) - t in the game camera's axes; seen from the head: p_h = hc^T p_g
    const float B[9] = {D * g_hud.tg[0] * s, 0.f, -t[0], 0.f, D * g_hud.tg[1] * s, -t[1], 0.f, 0.f, -D - t[2]};
    float hct[9], A[9];
    Transpose3(hc, hct);
    Mul3(hct, B, A);
    float r[12] = {A[0] / tr_x, A[1] / tr_x, A[2] / tr_x, 0.f, A[3] / tr_y, A[4] / tr_y, A[5] / tr_y, 0.f, -A[6], -A[7], -A[8], 0.f};
    if (!Finite3(r, 12)) {
        g_hud.valid = false;
        return;
    }
    std::memcpy(g_hud.rows, r, sizeof(r));
    g_hud.valid = true;
}

// NoteCamera (under g.head_mutex): the publish entry a frame was rendered with, found by its view's rotation rows in the
// stub's ring. c = the frame's scene constants (rows 0..2 = the view's columns, see CamDump). Null: not found.
const HeadCam::Used* HeadCamUsedFor(const float* c);
bool HeadCamPoseFor(const float* c, Pose& out) {
    const HeadCam::Used* u = HeadCamUsedFor(c);
    if (!u || !u->head) {
        return false; // unknown, or rendered without the head (identity): caller uses its fallback
    }
    out = u->pose;
    return true;
}

const HeadCam::Used* HeadCamUsedFor(const float* c) {
    if (!g_hc.page) {
        return nullptr;
    }
    u64 best = 0;
    for (int e = 0; e < 16; ++e) {
        const u8* entry = g_hc.page + 0x600 + e * 0x40;
        u64 serial = 0;
        std::memcpy(&serial, entry, 8);
        if (serial == 0 || serial <= best) {
            continue;
        }
        const float* rows = reinterpret_cast<const float*>(entry + 0x10); // M' rows 0..2 (4 floats each)
        bool same = true;
        for (int i = 0; i < 3 && same; ++i) {
            for (int j = 0; j < 3; ++j) {
                if (std::abs(rows[i * 4 + j] - c[j * 4 + i]) > 2e-6f) {
                    same = false;
                    break;
                }
            }
        }
        if (same) {
            best = serial;
        }
    }
    const HeadCam::Used& u = g_hc.used[best % 64];
    if (best == 0 || u.serial != best) {
        ++g_hc.unmatched;
        return nullptr;
    }
    ++g_hc.matched;
    return &u;
}
#endif


bool UiTransform(u64 vs_hash, u32 target_width, u32 target_height, float* rows) {
#ifdef _WIN32
    const bool world = HeadMode() && g_hud_world;
#else
    const bool world = false;
#endif
    if (!UiDraw(vs_hash, target_width, target_height, world)) {
        return false;
    }
#ifdef _WIN32
    if (world) {
        if (!g_hud.valid) {
            return false;
        }
        std::memcpy(rows, g_hud.rows, sizeof(g_hud.rows));
        return true;
    }
#endif
    const float s = UiScale(vs_hash, target_width, target_height);
    if (s == 0.f) {
        return false;
    }
    const float r[12] = {s, 0.f, 0.f, 0.f, 0.f, s, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    std::memcpy(rows, r, sizeof(r));
    return true;
}

// Called for every copy of the game's 352-byte scene constants (read only: the game's camera is never modified; the head
// only steers it through the right stick). Notes the camera for the stick loop and the layer pose: the layer carries the
// game's ACTUAL view orientation relative to the recentre, so the compositor reprojects only the stick loop's lag.
void NoteCamera(const float* c) {
    if (!g.running || !g.session) {
        return;
    }
    // Only the GR2 scene constants (layout in CameraMotion::OnConstants): far 10000, near in (0, 1), render size,
    // a perspective projection with w = -1.
    if (!(c[69] == 10000.0f && c[68] > 0.0f && c[68] < 1.0f && c[64] >= 64.0f && c[65] >= 64.0f && c[16] != 0.0f &&
          c[21] != 0.0f && c[31] == 0.0f && c[26] < -0.9f && c[26] > -1.1f)) {
        return;
    }
    // Only the main camera: shadow and probe cameras share this layout. The main one renders at the game's resolution
    // (16:9, 1280 wide or more: 1080p, 1440p, 4K with the resolution mods); GR2_VR_MAIN=WxH pins it.
    {
        static const unsigned pinned = [] {
            const char* e = std::getenv("GR2_VR_MAIN");
            unsigned w = 0, h = 0;
            if (e && std::sscanf(e, "%ux%u", &w, &h) == 2) {
                return (w << 16) | h;
            }
            return 0u;
        }();
        const u32 w = u32(c[64]), h = u32(c[65]);
        const bool main_size = pinned ? (w == (pinned >> 16) && h == (pinned & 0xffff))
                                      : (w >= 1280 && std::abs(float(w) / float(h) - 16.f / 9.f) < 0.02f);
        if (!main_size) {
            return;
        }
    }
#ifdef _WIN32
    CamDump(c);
#endif
    std::scoped_lock lock{g.head_mutex};
    if (!g.head_valid) {
        return;
    }
    bool recentred_now = false;
    if (g.recenter_pending || !g.ref_set) {
        MakeReference(g.head, g.ref);
        g.ref_set = true;
        g.recenter_pending = false;
        recentred_now = true;
        Log("recentred");
    }
    // Head movement since the recentre, in the reference's axes.
    float ref_m[9], head_m[9], ref_t[9], H[9];
    QuatToMat(g.ref.q, ref_m);
    QuatToMat(g.head.q, head_m);
    Transpose3(ref_m, ref_t);
    Mul3(ref_t, head_m, H);
    // The game's camera now: orientation matrix whose columns are the view's rows.
    float cm[9];
    for (int j = 0; j < 3; ++j) {
        for (int k = 0; k < 3; ++k) {
            cm[k * 3 + j] = c[4 * j + k];
        }
    }
    if (!g.cm0_valid || recentred_now) {
        std::memcpy(g.cm0, cm, sizeof(cm));
        g.cm0_valid = true;
        g.user_yaw = g.user_pitch = 0.f;
    }
    {
        // Kat's up: kept perpendicular to the camera's right axis with the smallest change each frame (a pitch leaves it
        // alone, a turn about Kat's up leaves it alone, a roll of the camera with Kat's gravity carries it along). The
        // recentre camera is carried by the same rotation, so the game's "up" stays the player's real up (as in the flat
        // game, where the screen stays level and the city turns). Within 1 degree of world up it is world up exactly, so
        // walking on the ground behaves as before.
        static const bool enabled = [] {
            const char* e = std::getenv("GR2_VR_KAT_UP");
            return !e || e[0] != '0';
        }();
        if (!g.up_valid) {
            g.up[0] = 0.f;
            g.up[1] = 1.f;
            g.up[2] = 0.f;
            g.up_valid = true;
        }
        if (enabled) {
            const float right[3] = {cm[0], cm[3], cm[6]}, cam_up[3] = {cm[1], cm[4], cm[7]};
            const float d = Dot3(g.up, right);
            float n[3] = {g.up[0] - d * right[0], g.up[1] - d * right[1], g.up[2] - d * right[2]};
            float len = std::sqrt(Dot3(n, n));
            if (len < 0.2f) {
                std::memcpy(n, cam_up, sizeof(n));
                len = std::sqrt(Dot3(n, n));
            }
            if (len > 1e-6f && std::isfinite(len)) {
                for (float& x : n) {
                    x /= len;
                }
                if (n[1] > 0.99985f) { // within 1 deg of world up
                    n[0] = 0.f;
                    n[1] = 1.f;
                    n[2] = 0.f;
                }
                float q[9], moved[9];
                MinRotation(g.up, n, q);
                Mul3(q, g.cm0, moved);
                std::memcpy(g.cm0, moved, sizeof(moved));
                std::memcpy(g.up, n, sizeof(n));
            }
        }
    }
    float cm0e[9];
    EffectiveCm0(g.cm0, g.up, g.user_yaw, g.user_pitch, cm0e);
    std::memcpy(g.head_rel, H, sizeof(H));
    std::memcpy(g.cm_now, cm, sizeof(cm));
    g.cm_now_valid = true;
    // The view the game really renders, relative to the reference: Hg = Cm0^T * Cm; layer orientation = ref * Hg.
    float cm0e_t[9], hg[9], pm[9];
    Transpose3(cm0e, cm0e_t);
    Mul3(cm0e_t, cm, hg);
    Mul3(ref_m, hg, pm);
    Pose rp = g.head;
    MatToQuat(pm, rp.q);
#ifdef _WIN32
    if (HeadMode()) {
        // Head camera: the frame shows the game's view turned by the head pose it was made with; a frame made without the
        // head (identity: just back from a menu) shows the game's view itself, which is the recentre direction.
        const HeadCam::Used* u = HeadCamUsedFor(c);
        if (u && u->head) {
            rp = u->pose;
            if (!g_hc.position) {
                std::memcpy(rp.p, g.head.p, sizeof(rp.p));
            }
        } else {
            rp = g.ref;
            std::memcpy(rp.p, g.head.p, sizeof(rp.p));
        }
        // this frame's HUD transform (the HUD is drawn after the scene, with these constants' frustum)
        BuildHud(u, 1.f / std::abs(c[16]), 1.f / std::abs(c[21]));
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - last >= std::chrono::seconds(2)) {
            last = now;
            if (Verbose())
            Log("head camera: head yaw %.1f pitch %.1f, orbit pitch %.1f; target %.2f ahead, camera %.1f deg above it; frames "
                "matched to their head pose %llu, unmatched %llu",
                g_hc.last_yaw, g_hc.last_pitch, g_hc.last_orbit_pitch, g_hc.last_d, g_hc.last_elev,
                (unsigned long long)g_hc.matched, (unsigned long long)g_hc.unmatched);
            g_hc.matched = g_hc.unmatched = 0;
        }
    }
#endif
    g.render_pose = rp;
    g.render_tan_x = 1.f / std::abs(c[16]);
    g.render_tan_y = 1.f / std::abs(c[21]);
    g.render_valid = true;
    // Native stereo: each view's clip offset (the eyes' parallax), P * (-+ipd/2, 0, 0) in view space.
    if (g.stereo_mv) {
        float deltas[8]{};
        for (int e = 0; e < 2; ++e) {
            const double tau = -(e ? 0.5 : -0.5) * g.ipd * g.world_scale; // view 0 = left eye
            for (int i = 0; i < 4; ++i) {
                deltas[e * 4 + i] = float(c[16 + i * 4] * tau);
            }
        }
        Vulkan::Vr::Multiview::SetDeltas(deltas);
    }
}
} // namespace Vulkan::Vr

// Called by the runtime once the guest executable is mapped (the wider-FOV code patch needs its address).
extern "C" void tlggpu_vr_set_image(uintptr_t image, uint64_t size) {
#ifdef _WIN32
    Vulkan::Vr::SetGuestImage(image, size);
#endif
}
