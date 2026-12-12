// Insomniac GPU benchmark: Vulkan 1.1 renderer for the Sakura scene.
//
// Frame: shadow map -> planar water reflection -> HDR main pass -> sun shafts ->
// compute bloom chain -> tonemap/composite into the offscreen image or the
// swapchain. Vulkan is loaded at runtime (volk), so the binary never links
// against vulkan-1.dll / libvulkan.so.
#if defined(_WIN32)
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__ANDROID__)
#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif
#elif defined(__linux__)
#ifndef VK_USE_PLATFORM_XCB_KHR
#define VK_USE_PLATFORM_XCB_KHR
#endif
#include <dlfcn.h>
#endif
#include "volk.h"

#include "insomniac/insomniac_gpu.h"
#include "sakura_geometry.hpp"
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" const unsigned char ins_sakura_pack[];
extern "C" const size_t ins_sakura_pack_size;

namespace insgpu {
namespace {

#include "generated/shaders.inc"

// Texture pack written by tools/pack_textures.py (see that file for the layout).
struct PackedTexture {
    std::string name;
    uint32_t width, height, mips, channels;
    std::vector<std::vector<uint8_t>> levels;  // expanded to 4 (colour) or 2 (normal) channels
};

std::vector<PackedTexture> load_texture_pack() {
    const unsigned char* p = ins_sakura_pack;
    if (ins_sakura_pack_size < 12 || std::memcmp(p, "INSPACK1", 8) != 0) throw std::runtime_error("texture pack corrupt");
    uint32_t count;
    std::memcpy(&count, p + 8, 4);
    size_t offset = 12;
    std::vector<PackedTexture> textures(count);
    size_t rawTotal = 0;
    for (auto& t : textures) {
        char name[17] = {};
        std::memcpy(name, p + offset, 16);
        uint32_t fields[4];
        std::memcpy(fields, p + offset + 16, 16);
        offset += 32;
        t.name = name;
        t.width = fields[0];
        t.height = fields[1];
        t.mips = fields[2];
        t.channels = fields[3];
        for (uint32_t m = 0, w = t.width, h = t.height; m < t.mips; ++m, w = std::max(1u, w / 2), h = std::max(1u, h / 2))
            rawTotal += static_cast<size_t>(w) * h * t.channels;
    }
    std::vector<uint8_t> raw(rawTotal);
    uLongf rawLen = static_cast<uLongf>(rawTotal);
    if (uncompress(raw.data(), &rawLen, p + offset, static_cast<uLong>(ins_sakura_pack_size - offset)) != Z_OK || rawLen != rawTotal)
        throw std::runtime_error("texture pack decompression failed");
    size_t cursor = 0;
    for (auto& t : textures) {
        for (uint32_t m = 0, w = t.width, h = t.height; m < t.mips; ++m, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
            const size_t px = static_cast<size_t>(w) * h;
            std::vector<uint8_t> level(px * (t.channels == 3 ? 4 : 2));
            for (size_t i = 0; i < px; ++i) {
                if (t.channels == 3) {
                    level[i * 4 + 0] = raw[cursor + i * 3 + 0];
                    level[i * 4 + 1] = raw[cursor + i * 3 + 1];
                    level[i * 4 + 2] = raw[cursor + i * 3 + 2];
                    level[i * 4 + 3] = 255;
                } else {
                    level[i * 2 + 0] = raw[cursor + i * 2 + 0];
                    level[i * 2 + 1] = raw[cursor + i * 2 + 1];
                }
            }
            cursor += px * t.channels;
            t.levels.push_back(std::move(level));
        }
    }
    return textures;
}

using Clock = std::chrono::steady_clock;
std::atomic<int> g_progress{0};
std::atomic<bool> g_cancel{false};

struct VkError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw VkError(std::string(what) + " failed (VkResult " + std::to_string(r) + ")");
}

std::string json_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out;
}

// ---------------------------------------------------------------- math

struct Mat4 {
    float m[16];  // column-major
};

Mat4 mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a.m[k * 4 + row] * b.m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    return r;
}

Mat4 identity() {
    Mat4 r{};
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
    return r;
}

Mat4 inverse(const Mat4& mat) {
    const float* m = mat.m;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    det = det != 0.f ? 1.f / det : 0.f;
    Mat4 r;
    for (int i = 0; i < 16; ++i) r.m[i] = inv[i] * det;
    return r;
}

struct Vec3 {
    float x, y, z;
};
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 norm3(Vec3 a) {
    const float l = std::sqrt(dot3(a, a));
    return {a.x / l, a.y / l, a.z / l};
}

Mat4 look_at(Vec3 eye, Vec3 target, Vec3 up) {
    const Vec3 f = norm3(sub(target, eye));
    const Vec3 s = norm3(cross3(f, up));
    const Vec3 u = cross3(s, f);
    Mat4 r = identity();
    r.m[0] = s.x; r.m[4] = s.y; r.m[8] = s.z;
    r.m[1] = u.x; r.m[5] = u.y; r.m[9] = u.z;
    r.m[2] = -f.x; r.m[6] = -f.y; r.m[10] = -f.z;
    r.m[12] = -dot3(s, eye);
    r.m[13] = -dot3(u, eye);
    r.m[14] = dot3(f, eye);
    return r;
}

// Vulkan clip space: y down, depth 0..1.
Mat4 perspective(float fovy, float aspect, float zn, float zf) {
    const float f = 1.f / std::tan(fovy * 0.5f);
    Mat4 r{};
    r.m[0] = f / aspect;
    r.m[5] = -f;
    r.m[10] = zf / (zn - zf);
    r.m[11] = -1.f;
    r.m[14] = zn * zf / (zn - zf);
    return r;
}

Mat4 ortho(float l, float rr, float b, float t, float zn, float zf) {
    Mat4 r = identity();
    r.m[0] = 2.f / (rr - l);
    r.m[5] = 2.f / (t - b);
    r.m[10] = -1.f / (zf - zn);
    r.m[12] = -(rr + l) / (rr - l);
    r.m[13] = -(t + b) / (t - b);
    r.m[14] = -zn / (zf - zn);
    return r;
}

struct SceneUniforms {
    Mat4 viewProj;
    Mat4 invViewProj;
    Mat4 lightViewProj;
    float camPos[4];
    float sunDir[4];
    float sunColor[4];
    float misc[4];
    float screen[4];
};

// ---------------------------------------------------------------- windows

struct Window {
    virtual ~Window() = default;
    virtual const char* surface_extension() const = 0;
    virtual VkSurfaceKHR create_surface(VkInstance instance) = 0;
    virtual bool pump() = 0;  // false once the user closed the window
};

#if defined(_WIN32)
struct Win32Window : Window {
    HWND hwnd = nullptr;
    static bool& closed() {
        static bool value = false;
        return value;
    }
    static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_CLOSE) {
            closed() = true;
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    Win32Window(int w, int h) {
        closed() = false;
        WNDCLASSW wc{};
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
        wc.lpszClassName = L"InsomniacGpuWindow";
        RegisterClassW(&wc);
        RECT r{0, 0, w, h};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"Insomniac GPU · Sakura", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                               wc.hInstance, nullptr);
        if (!hwnd) throw VkError("could not create a window");
    }
    ~Win32Window() override {
        if (hwnd) DestroyWindow(hwnd);
    }
    const char* surface_extension() const override { return VK_KHR_WIN32_SURFACE_EXTENSION_NAME; }
    VkSurfaceKHR create_surface(VkInstance instance) override {
        VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        ci.hinstance = GetModuleHandleW(nullptr);
        ci.hwnd = hwnd;
        VkSurfaceKHR s;
        check(vkCreateWin32SurfaceKHR(instance, &ci, nullptr, &s), "vkCreateWin32SurfaceKHR");
        return s;
    }
    bool pump() override {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return !closed();
    }
};
#elif defined(__ANDROID__)
struct AndroidWindow : Window {
    ANativeWindow* window;
    explicit AndroidWindow(void* w) : window(static_cast<ANativeWindow*>(w)) {}
    const char* surface_extension() const override { return VK_KHR_ANDROID_SURFACE_EXTENSION_NAME; }
    VkSurfaceKHR create_surface(VkInstance instance) override {
        VkAndroidSurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
        ci.window = window;
        VkSurfaceKHR s;
        check(vkCreateAndroidSurfaceKHR(instance, &ci, nullptr, &s), "vkCreateAndroidSurfaceKHR");
        return s;
    }
    bool pump() override { return true; }
};
#elif defined(__linux__)
// XCB loaded at runtime so headless machines need no X libraries.
struct XcbWindow : Window {
    void* lib = nullptr;
    xcb_connection_t* conn = nullptr;
    xcb_window_t window = 0;
    xcb_atom_t deleteAtom = 0;
    decltype(&xcb_poll_for_event) poll = nullptr;
    decltype(&xcb_destroy_window) destroy = nullptr;
    decltype(&xcb_disconnect) disconnect = nullptr;
    bool closed = false;

    template <typename T>
    T sym(const char* name) {
        void* p = dlsym(lib, name);
        if (!p) throw VkError(std::string("libxcb is missing ") + name);
        return reinterpret_cast<T>(p);
    }
    XcbWindow(int w, int h) {
        lib = dlopen("libxcb.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!lib) throw VkError("onscreen mode needs an X11/XWayland display (libxcb.so.1 not found)");
        auto connect = sym<decltype(&xcb_connect)>("xcb_connect");
        auto hasError = sym<decltype(&xcb_connection_has_error)>("xcb_connection_has_error");
        auto getSetup = sym<decltype(&xcb_get_setup)>("xcb_get_setup");
        auto roots = sym<decltype(&xcb_setup_roots_iterator)>("xcb_setup_roots_iterator");
        auto genId = sym<decltype(&xcb_generate_id)>("xcb_generate_id");
        auto create = sym<decltype(&xcb_create_window)>("xcb_create_window");
        auto map = sym<decltype(&xcb_map_window)>("xcb_map_window");
        auto flush = sym<decltype(&xcb_flush)>("xcb_flush");
        auto intern = sym<decltype(&xcb_intern_atom)>("xcb_intern_atom");
        auto internReply = sym<decltype(&xcb_intern_atom_reply)>("xcb_intern_atom_reply");
        auto changeProp = sym<decltype(&xcb_change_property)>("xcb_change_property");
        poll = sym<decltype(&xcb_poll_for_event)>("xcb_poll_for_event");
        destroy = sym<decltype(&xcb_destroy_window)>("xcb_destroy_window");
        disconnect = sym<decltype(&xcb_disconnect)>("xcb_disconnect");

        conn = connect(nullptr, nullptr);
        if (!conn || hasError(conn)) throw VkError("cannot connect to the X server (is DISPLAY set?)");
        xcb_screen_t* screen = roots(getSetup(conn)).data;
        window = genId(conn);
        uint32_t values[2] = {screen->black_pixel, XCB_EVENT_MASK_STRUCTURE_NOTIFY};
        create(conn, XCB_COPY_FROM_PARENT, window, screen->root, 0, 0, static_cast<uint16_t>(w),
               static_cast<uint16_t>(h), 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
               XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values);
        const char* title = "Insomniac GPU - Sakura";
        changeProp(conn, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8,
                   static_cast<uint32_t>(std::strlen(title)), title);
        auto protoCookie = intern(conn, 1, 12, "WM_PROTOCOLS");
        auto deleteCookie = intern(conn, 0, 16, "WM_DELETE_WINDOW");
        xcb_intern_atom_reply_t* proto = internReply(conn, protoCookie, nullptr);
        xcb_intern_atom_reply_t* del = internReply(conn, deleteCookie, nullptr);
        if (proto && del) {
            deleteAtom = del->atom;
            changeProp(conn, XCB_PROP_MODE_REPLACE, window, proto->atom, XCB_ATOM_ATOM, 32, 1, &deleteAtom);
        }
        std::free(proto);
        std::free(del);
        map(conn, window);
        flush(conn);
    }
    ~XcbWindow() override {
        if (conn) {
            destroy(conn, window);
            disconnect(conn);
        }
        if (lib) dlclose(lib);
    }
    const char* surface_extension() const override { return VK_KHR_XCB_SURFACE_EXTENSION_NAME; }
    VkSurfaceKHR create_surface(VkInstance instance) override {
        VkXcbSurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR};
        ci.connection = conn;
        ci.window = window;
        VkSurfaceKHR s;
        check(vkCreateXcbSurfaceKHR(instance, &ci, nullptr, &s), "vkCreateXcbSurfaceKHR");
        return s;
    }
    bool pump() override {
        while (xcb_generic_event_t* e = poll(conn)) {
            if ((e->response_type & 0x7f) == XCB_CLIENT_MESSAGE &&
                reinterpret_cast<xcb_client_message_event_t*>(e)->data.data32[0] == deleteAtom)
                closed = true;
            std::free(e);
        }
        return !closed;
    }
};
#endif

std::unique_ptr<Window> make_window(int w, int h, void* native) {
#if defined(_WIN32)
    (void)native;
    return std::make_unique<Win32Window>(w, h);
#elif defined(__ANDROID__)
    (void)w;
    (void)h;
    if (!native) throw VkError("onscreen mode on Android needs an ANativeWindow");
    return std::make_unique<AndroidWindow>(native);
#elif defined(__linux__)
    (void)native;
    return std::make_unique<XcbWindow>(w, h);
#else
    (void)w; (void)h; (void)native;
    throw VkError("onscreen mode is not supported on this platform");
#endif
}

// ---------------------------------------------------------------- instance / devices

bool layer_available(const char* name) {
    uint32_t n = 0;
    vkEnumerateInstanceLayerProperties(&n, nullptr);
    std::vector<VkLayerProperties> layers(n);
    vkEnumerateInstanceLayerProperties(&n, layers.data());
    for (const auto& l : layers)
        if (std::strcmp(l.layerName, name) == 0) return true;
    return false;
}

bool extension_available(const char* name) {
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> exts(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, exts.data());
    for (const auto& e : exts)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                              VkDebugUtilsMessageTypeFlagsEXT,
                                              const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        std::fprintf(stderr, "[vulkan] %s\n", data->pMessage);
    return VK_FALSE;
}

struct Instance {
    VkInstance handle = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    bool validation = false;

    explicit Instance(const char* surfaceExt) {
        if (volkInitialize() != VK_SUCCESS) throw VkError("vulkan_unavailable: no Vulkan loader on this system");
        if (volkGetInstanceVersion() < VK_API_VERSION_1_1) throw VkError("vulkan_unavailable: Vulkan 1.1 required");
        std::vector<const char*> exts;
        std::vector<const char*> layers;
        if (surfaceExt) {
            exts.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
            exts.push_back(surfaceExt);
        }
        const char* env = std::getenv("INS_VK_VALIDATION");
        validation = env && env[0] == '1' && layer_available("VK_LAYER_KHRONOS_validation") &&
                     extension_available(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (validation) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Insomniac";
        app.pEngineName = "Insomniac";
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = static_cast<uint32_t>(exts.size());
        ci.ppEnabledExtensionNames = exts.data();
        ci.enabledLayerCount = static_cast<uint32_t>(layers.size());
        ci.ppEnabledLayerNames = layers.data();
        check(vkCreateInstance(&ci, nullptr, &handle), "vkCreateInstance");
        volkLoadInstanceOnly(handle);
        if (validation) {
            VkDebugUtilsMessengerCreateInfoEXT di{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            di.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            di.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            di.pfnUserCallback = debug_callback;
            vkCreateDebugUtilsMessengerEXT(handle, &di, nullptr, &messenger);
        }
    }
    ~Instance() {
        if (messenger) vkDestroyDebugUtilsMessengerEXT(handle, messenger, nullptr);
        if (handle) vkDestroyInstance(handle, nullptr);
    }
    std::vector<VkPhysicalDevice> devices() const {
        uint32_t n = 0;
        vkEnumeratePhysicalDevices(handle, &n, nullptr);
        std::vector<VkPhysicalDevice> d(n);
        vkEnumeratePhysicalDevices(handle, &n, d.data());
        d.erase(std::remove_if(d.begin(), d.end(), [](VkPhysicalDevice p) {
                    VkPhysicalDeviceProperties props;
                    vkGetPhysicalDeviceProperties(p, &props);
                    return props.apiVersion < VK_API_VERSION_1_1;
                }), d.end());
        return d;
    }
};

const char* device_type_name(VkPhysicalDeviceType t) {
    switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
    default: return "other";
    }
}

std::string device_json(VkPhysicalDevice p, int index) {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(p, &props);
    std::string driverName, driverInfo;
    if (props.apiVersion >= VK_API_VERSION_1_2) {
        VkPhysicalDeviceDriverProperties drv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &drv;
        vkGetPhysicalDeviceProperties2(p, &p2);
        driverName = drv.driverName;
        driverInfo = drv.driverInfo;
    }
    std::ostringstream o;
    o << "{\"index\":" << index << ",\"name\":\"" << json_escape(props.deviceName) << "\""
      << ",\"type\":\"" << device_type_name(props.deviceType) << "\""
      << ",\"vendorId\":" << props.vendorID << ",\"deviceId\":" << props.deviceID
      << ",\"apiVersion\":\"" << VK_API_VERSION_MAJOR(props.apiVersion) << "." << VK_API_VERSION_MINOR(props.apiVersion)
      << "." << VK_API_VERSION_PATCH(props.apiVersion) << "\""
      << ",\"driverVersion\":" << props.driverVersion
      << ",\"driverName\":\"" << json_escape(driverName) << "\",\"driverInfo\":\"" << json_escape(driverInfo) << "\"}";
    return o.str();
}

int default_device(const std::vector<VkPhysicalDevice>& devs) {
    for (VkPhysicalDeviceType want : {VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU}) {
        for (size_t i = 0; i < devs.size(); ++i) {
            VkPhysicalDeviceProperties props;
            vkGetPhysicalDeviceProperties(devs[i], &props);
            if (props.deviceType == want) return static_cast<int>(i);
        }
    }
    return devs.empty() ? -1 : 0;
}

// ---------------------------------------------------------------- device-level helpers

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0;
};

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
};

struct Device {
    VkPhysicalDevice phys;
    VkDevice dev = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memProps{};
    VkPhysicalDeviceProperties props{};
    uint32_t timestampBits = 0;

    Device(VkPhysicalDevice p, VkSurfaceKHR surface) : phys(p) {
        vkGetPhysicalDeviceProperties(p, &props);
        vkGetPhysicalDeviceMemoryProperties(p, &memProps);
        uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(p, &n, nullptr);
        std::vector<VkQueueFamilyProperties> fams(n);
        vkGetPhysicalDeviceQueueFamilyProperties(p, &n, fams.data());
        bool found = false;
        for (uint32_t i = 0; i < n; ++i) {
            const VkQueueFlags need = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((fams[i].queueFlags & need) != need) continue;
            if (surface) {
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(p, i, surface, &present);
                if (!present) continue;
            }
            family = i;
            timestampBits = fams[i].timestampValidBits;
            found = true;
            break;
        }
        if (!found) throw VkError("no graphics+compute queue" + std::string(surface ? " with present support" : ""));
        const float priority = 1.f;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueFamilyIndex = family;
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;
        const char* swapExt = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        ci.queueCreateInfoCount = 1;
        ci.pQueueCreateInfos = &qi;
        ci.enabledExtensionCount = surface ? 1 : 0;
        ci.ppEnabledExtensionNames = &swapExt;
        check(vkCreateDevice(p, &ci, nullptr, &dev), "vkCreateDevice");
        volkLoadDevice(dev);
        vkGetDeviceQueue(dev, family, 0, &queue);
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = family;
        check(vkCreateCommandPool(dev, &pi, nullptr, &pool), "vkCreateCommandPool");
    }
    ~Device() {
        if (dev) {
            vkDeviceWaitIdle(dev);
            vkDestroyCommandPool(dev, pool, nullptr);
            vkDestroyDevice(dev, nullptr);
        }
    }

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & want) == want) return i;
        throw VkError("no suitable memory type");
    }

    bool supports(VkFormat f, VkFormatFeatureFlags features) const {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(phys, f, &fp);
        return (fp.optimalTilingFeatures & features) == features;
    }

    Buffer buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible) {
        Buffer b;
        b.size = size;
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size = size;
        ci.usage = usage;
        check(vkCreateBuffer(dev, &ci, nullptr, &b.buffer), "vkCreateBuffer");
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, b.buffer, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = memory_type(req.memoryTypeBits, hostVisible
            ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
            : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(dev, &ai, nullptr, &b.memory), "vkAllocateMemory");
        vkBindBufferMemory(dev, b.buffer, b.memory, 0);
        if (hostVisible) vkMapMemory(dev, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped);
        return b;
    }

    void destroy(Buffer& b) {
        if (b.buffer) vkDestroyBuffer(dev, b.buffer, nullptr);
        if (b.memory) vkFreeMemory(dev, b.memory, nullptr);
        b = Buffer{};
    }

    Image image(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t mips = 1) {
        Image img;
        img.format = format;
        img.width = w;
        img.height = h;
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = {w, h, 1};
        ci.mipLevels = mips;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = usage;
        check(vkCreateImage(dev, &ci, nullptr, &img.image), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, img.image, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(dev, &ai, nullptr, &img.memory), "vkAllocateMemory");
        vkBindImageMemory(dev, img.image, img.memory, 0);
        img.view = view(img.image, format, aspect, mips);
        return img;
    }

    VkImageView view(VkImage image, VkFormat format, VkImageAspectFlags aspect, uint32_t mips = 1) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {aspect, 0, mips, 0, 1};
        VkImageView v;
        check(vkCreateImageView(dev, &vi, nullptr, &v), "vkCreateImageView");
        return v;
    }

    void destroy(Image& i) {
        if (i.view) vkDestroyImageView(dev, i.view, nullptr);
        if (i.image) vkDestroyImage(dev, i.image, nullptr);
        if (i.memory) vkFreeMemory(dev, i.memory, nullptr);
        i = Image{};
    }

    template <typename F>
    void submit_now(F&& record) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkCommandBuffer cmd;
        check(vkAllocateCommandBuffers(dev, &ai, &cmd), "vkAllocateCommandBuffers");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);
        record(cmd);
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit");
        vkQueueWaitIdle(queue);
        vkFreeCommandBuffers(dev, pool, 1, &cmd);
    }

    Buffer upload(const void* data, VkDeviceSize size, VkBufferUsageFlags usage) {
        Buffer staging = buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
        std::memcpy(staging.mapped, data, static_cast<size_t>(size));
        Buffer dst = buffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
        submit_now([&](VkCommandBuffer cmd) {
            VkBufferCopy region{0, 0, size};
            vkCmdCopyBuffer(cmd, staging.buffer, dst.buffer, 1, &region);
        });
        destroy(staging);
        return dst;
    }

    VkShaderModule shader(const uint32_t* code, size_t bytes) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = bytes;
        ci.pCode = code;
        VkShaderModule m;
        check(vkCreateShaderModule(dev, &ci, nullptr, &m), "vkCreateShaderModule");
        return m;
    }
};

void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                   VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage,
                   VkPipelineStageFlags dstStage) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

void memory_barrier(VkCommandBuffer cmd, VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage,
                    VkPipelineStageFlags dstStage) {
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 1, &b, 0, nullptr, 0, nullptr);
}

// Render pass with explicit external dependencies so attachments written here
// are visible to later shader reads (and previous readers finished first).
VkRenderPass make_render_pass(VkDevice dev, VkFormat color, VkImageLayout colorFinal, VkFormat depth,
                              VkImageLayout depthFinal, bool storeDepth) {
    std::vector<VkAttachmentDescription> atts;
    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    if (color != VK_FORMAT_UNDEFINED) {
        VkAttachmentDescription a{};
        a.format = color;
        a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        a.finalLayout = colorFinal;
        colorRef.attachment = static_cast<uint32_t>(atts.size());
        atts.push_back(a);
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &colorRef;
    }
    if (depth != VK_FORMAT_UNDEFINED) {
        VkAttachmentDescription a{};
        a.format = depth;
        a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        a.storeOp = storeDepth ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        a.finalLayout = depthFinal;
        depthRef.attachment = static_cast<uint32_t>(atts.size());
        atts.push_back(a);
        sub.pDepthStencilAttachment = &depthRef;
    }
    VkSubpassDependency deps[2] = {};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                           VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                           VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = static_cast<uint32_t>(atts.size());
    ci.pAttachments = atts.data();
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    ci.dependencyCount = 2;
    ci.pDependencies = deps;
    VkRenderPass rp;
    check(vkCreateRenderPass(dev, &ci, nullptr, &rp), "vkCreateRenderPass");
    return rp;
}

struct PipelineDesc {
    VkShaderModule vs = VK_NULL_HANDLE;
    VkShaderModule fs = VK_NULL_HANDLE;
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool depthTest = true;
    bool depthWrite = true;
    VkCompareOp depthCompare = VK_COMPARE_OP_LESS_OR_EQUAL;
    bool depthBias = false;
    bool hasColor = true;
    bool colorWrite = true;
    bool additive = false;  // ONE + ONE colour blending
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};

VkPipeline make_pipeline(VkDevice dev, const PipelineDesc& d) {
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = d.vs;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = d.fs;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = static_cast<uint32_t>(d.bindings.size());
    vi.pVertexBindingDescriptions = d.bindings.data();
    vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(d.attributes.size());
    vi.pVertexAttributeDescriptions = d.attributes.data();
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = d.topology;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;  // mirrored reflection flips winding; keep identical work in both passes
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.f;
    rs.depthBiasEnable = d.depthBias ? VK_TRUE : VK_FALSE;
    rs.depthBiasConstantFactor = 1.5f;
    rs.depthBiasSlopeFactor = 2.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = d.depthTest ? VK_TRUE : VK_FALSE;
    ds.depthWriteEnable = d.depthWrite ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp = d.depthCompare;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = d.colorWrite ? 0xF : 0;
    if (d.additive) {
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.srcAlphaBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = d.hasColor ? 1 : 0;
    cb.pAttachments = &blend;
    const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = d.fs ? 2 : 1;
    ci.pStages = stages;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = d.layout;
    ci.renderPass = d.renderPass;
    VkPipeline p;
    check(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p), "vkCreateGraphicsPipelines");
    return p;
}

void set_viewport(VkCommandBuffer cmd, uint32_t w, uint32_t h) {
    VkViewport v{0, 0, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
    VkRect2D s{{0, 0}, {w, h}};
    vkCmdSetViewport(cmd, 0, 1, &v);
    vkCmdSetScissor(cmd, 0, 1, &s);
}

// ---------------------------------------------------------------- the renderer

constexpr int kFramesInFlight = 2;
constexpr uint32_t kShadowSize = 2048;
constexpr int kBloomLevels = 6;
constexpr uint32_t kPetalCount = 6000;
constexpr uint32_t kGrassCandidates = 110000;
constexpr int kDumpFrame = 300;
// Camera path and animation loop: 600 frames (10 s of scene time).
constexpr int kLoopFrames = 600;

struct PushScene {
    int32_t pass;
    int32_t shape;
};

struct Swapchain {
    VkSwapchainKHR handle = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkSemaphore> renderDone;
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
};

class SakuraRenderer {
public:
    SakuraRenderer(Device& d, uint32_t width, uint32_t height, VkSurfaceKHR surface)
        : dev_(d), width_(width), height_(height), surface_(surface) {
        geo_ = build_sakura_scene(kGrassCandidates);
        create_formats();
        create_targets();
        load_textures();
        create_render_passes();
        create_descriptors();
        create_pipelines();
        upload_geometry();
        create_frame_resources();
        if (surface_) create_swapchain();
    }

    ~SakuraRenderer() {
        VkDevice d = dev_.dev;
        vkDeviceWaitIdle(d);
        destroy_swapchain();
        for (auto& f : frames_) {
            vkDestroyFence(d, f.fence, nullptr);
            vkDestroySemaphore(d, f.imageReady, nullptr);
            for (auto& u : f.ubo) dev_.destroy(u);
            if (f.queries) vkDestroyQueryPool(d, f.queries, nullptr);
        }
        for (VkPipeline p : pipelines_) vkDestroyPipeline(d, p, nullptr);
        for (VkShaderModule m : modules_) vkDestroyShaderModule(d, m, nullptr);
        vkDestroyPipelineLayout(d, sceneLayout_, nullptr);
        vkDestroyPipelineLayout(d, compositeLayout_, nullptr);
        vkDestroyPipelineLayout(d, bloomLayout_, nullptr);
        vkDestroyDescriptorPool(d, descPool_, nullptr);
        vkDestroyDescriptorSetLayout(d, sceneSetLayout_, nullptr);
        vkDestroyDescriptorSetLayout(d, compositeSetLayout_, nullptr);
        vkDestroyDescriptorSetLayout(d, bloomSetLayout_, nullptr);
        vkDestroyDescriptorSetLayout(d, volumeSetLayout_, nullptr);
        vkDestroyPipelineLayout(d, volumeLayout_, nullptr);
        vkDestroySampler(d, pointSampler_, nullptr);
        vkDestroySampler(d, linearSampler_, nullptr);
        vkDestroySampler(d, shadowSampler_, nullptr);
        for (VkFramebuffer fb : {fbShadow_, fbReflection_, fbMain_, fbOffscreen_}) vkDestroyFramebuffer(d, fb, nullptr);
        for (VkRenderPass rp : {rpShadow_, rpHdr_, rpOffscreen_}) vkDestroyRenderPass(d, rp, nullptr);
        if (rpSwap_) vkDestroyRenderPass(d, rpSwap_, nullptr);
        for (Image* i : {&shadow_, &reflColor_, &reflDepth_, &hdrColor_, &hdrDepth_, &offscreen_, &dummy_, &scatter_}) dev_.destroy(*i);
        for (auto& b : bloom_) dev_.destroy(b);
        for (auto& t : textures_) dev_.destroy(t);
        vkDestroySampler(d, textureSampler_, nullptr);
        for (Buffer* b : {&terrainVb_, &terrainIb_, &meshVb_, &meshIb_, &blossomVb_, &grassVb_}) dev_.destroy(*b);
    }

    size_t blossom_count() const { return geo_.blossoms.size(); }
    size_t grass_count() const { return geo_.grass.size(); }
    const char* scene_color_format() const { return sceneColorFormat_ == VK_FORMAT_B10G11R11_UFLOAT_PACK32 ? "B10G11R11" : "RGBA16F"; }
    size_t triangle_count() const { return (geo_.terrainIndices.size() + geo_.meshIndices.size()) / 3; }
    const char* present_mode_name() const {
        switch (swap_.presentMode) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "immediate";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "mailbox";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "fifo_relaxed";
        default: return "fifo";
        }
    }

    // Render one frame of scene time `sceneFrame`; returns false if the swapchain went away.
    bool render(double sceneFrame, bool toSwapchain, float overlayFps = -1.f) {
        Frame& f = frames_[slot_];
        auto t0 = Clock::now();
        vkWaitForFences(dev_.dev, 1, &f.fence, VK_TRUE, UINT64_MAX);
        waitMs_[0] += ms_since(t0);
        collect_timestamps(f);

        vkResetFences(dev_.dev, 1, &f.fence);
        update_uniforms(f, sceneFrame);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        VkCommandBuffer cmd = f.cmd;
        vkResetCommandBuffer(cmd, 0);
        vkBeginCommandBuffer(cmd, &bi);
        if (f.queries) vkCmdResetQueryPool(cmd, f.queries, 0, kStamps);
        stamp(cmd, f, 0);
        record_scene(cmd, f, static_cast<int>(sceneFrame));
        if (!toSwapchain) {
            record_composite(cmd, rpOffscreen_, fbOffscreen_, {width_, height_}, 1, static_cast<int>(sceneFrame), overlayFps);
            stamp(cmd, f, 6);
        }
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        f.queriesPending = f.queries != VK_NULL_HANDLE;
        if (!toSwapchain) {
            check(vkQueueSubmit(dev_.queue, 1, &si, f.fence), "vkQueueSubmit");
            slot_ = (slot_ + 1) % kFramesInFlight;
            return true;
        }

        // Onscreen: the scene is queued without waiting for a swapchain image, so
        // the GPU keeps working while the compositor holds the buffers; only the
        // final composite waits for the acquired image.
        check(vkQueueSubmit(dev_.queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit");
        uint32_t imageIndex = 0;
        t0 = Clock::now();
        VkResult r = vkAcquireNextImageKHR(dev_.dev, swap_.handle, UINT64_MAX, f.imageReady, VK_NULL_HANDLE, &imageIndex);
        waitMs_[1] += ms_since(t0);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            // Nothing will signal the fence for this slot: submit an empty batch that does.
            VkSubmitInfo empty{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            check(vkQueueSubmit(dev_.queue, 1, &empty, f.fence), "vkQueueSubmit");
            f.queriesPending = false;
            recreate_swapchain();
            return true;
        }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) check(r, "vkAcquireNextImageKHR");
        VkCommandBuffer pcmd = f.presentCmd;
        vkResetCommandBuffer(pcmd, 0);
        vkBeginCommandBuffer(pcmd, &bi);
        record_composite(pcmd, rpSwap_, swap_.framebuffers[imageIndex], swap_.extent, swapEncode_, static_cast<int>(sceneFrame), overlayFps);
        stamp(pcmd, f, 6);
        vkEndCommandBuffer(pcmd);
        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo ps{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        ps.commandBufferCount = 1;
        ps.pCommandBuffers = &pcmd;
        ps.waitSemaphoreCount = 1;
        ps.pWaitSemaphores = &f.imageReady;
        ps.pWaitDstStageMask = &waitStage;
        ps.signalSemaphoreCount = 1;
        ps.pSignalSemaphores = &swap_.renderDone[imageIndex];
        check(vkQueueSubmit(dev_.queue, 1, &ps, f.fence), "vkQueueSubmit");
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &swap_.renderDone[imageIndex];
        pi.swapchainCount = 1;
        pi.pSwapchains = &swap_.handle;
        pi.pImageIndices = &imageIndex;
        t0 = Clock::now();
        r = vkQueuePresentKHR(dev_.queue, &pi);
        waitMs_[2] += ms_since(t0);
        ++waitFrames_;
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) recreate_swapchain();
        else check(r, "vkQueuePresentKHR");
        slot_ = (slot_ + 1) % kFramesInFlight;
        return true;
    }

    void wait_idle() { vkQueueWaitIdle(dev_.queue); }

    void collect_pending() {
        for (auto& f : frames_) collect_timestamps(f);
    }

    // Call after wait_idle(): drops warm-up samples.
    // Onscreen: average CPU time blocked per frame (frame fence, acquire, present).
    std::string wait_json() const {
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        const double n = waitFrames_ ? static_cast<double>(waitFrames_) : 1.0;
        o << "{\"fence\":" << waitMs_[0] / n << ",\"acquire\":" << waitMs_[1] / n << ",\"present\":" << waitMs_[2] / n << "}";
        return o.str();
    }

    void reset_timing() {
        for (double& w : waitMs_) w = 0.0;
        waitFrames_ = 0;
        for (auto& f : frames_) f.queriesPending = false;
        for (double& v : passSum_) v = 0.0;
        passSamples_ = 0;
    }

    // {"shadow":ms,...} averaged over measured frames; empty if unsupported.
    std::string pass_json() const {
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        o << "{";
        if (passSamples_ > 0)
            for (int i = 0; i < kStamps - 1; ++i)
                o << (i ? "," : "") << "\"" << kPassNames[i] << "\":" << passSum_[i] / static_cast<double>(passSamples_);
        o << "}";
        return o.str();
    }

    // Render the dump frame offscreen and write it as binary PPM.
    void dump(const char* path, int sceneFrame) {
        wait_idle();
        render(sceneFrame, false);
        wait_idle();
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(width_) * height_ * 4;
        Buffer readback = dev_.buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
        dev_.submit_now([&](VkCommandBuffer cmd) {
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {width_, height_, 1};
            vkCmdCopyImageToBuffer(cmd, offscreen_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
        });
        FILE* f = std::fopen(path, "wb");
        if (!f) {
            dev_.destroy(readback);
            throw VkError(std::string("cannot write ") + path);
        }
        std::fprintf(f, "P6\n%u %u\n255\n", width_, height_);
        const auto* px = static_cast<const uint8_t*>(readback.mapped);
        std::vector<uint8_t> row(static_cast<size_t>(width_) * 3);
        for (uint32_t y = 0; y < height_; ++y) {
            for (uint32_t x = 0; x < width_; ++x) {
                const uint8_t* p = px + (static_cast<size_t>(y) * width_ + x) * 4;
                row[x * 3] = p[0];
                row[x * 3 + 1] = p[1];
                row[x * 3 + 2] = p[2];
            }
            std::fwrite(row.data(), 1, row.size(), f);
        }
        std::fclose(f);
        dev_.destroy(readback);
    }

private:
    struct Frame {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkCommandBuffer presentCmd = VK_NULL_HANDLE;  // onscreen: composite into the swapchain image
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore imageReady = VK_NULL_HANDLE;
        Buffer ubo[2];             // 0: reflection camera, 1: main camera
        VkDescriptorSet set[2] = {};
        VkDescriptorSet volumeSet = VK_NULL_HANDLE;
        VkQueryPool queries = VK_NULL_HANDLE;
        bool queriesPending = false;
    };
    // GPU timestamps between passes: per-pass cost, reported for tuning.
    static constexpr int kStamps = 7;
    static constexpr const char* kPassNames[kStamps - 1] = {"shadow", "reflection", "main", "sunShafts", "bloom", "composite"};
    double passSum_[kStamps - 1] = {};
    double waitMs_[3] = {};
    uint64_t waitFrames_ = 0;
    static double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
    uint64_t passSamples_ = 0;

    Device& dev_;
    uint32_t width_, height_;
    VkSurfaceKHR surface_;
    SceneGeometry geo_;
    VkFormat depthFormat_ = VK_FORMAT_UNDEFINED;
    VkFormat shadowFormat_ = VK_FORMAT_UNDEFINED;
    VkFormat sceneColorFormat_ = VK_FORMAT_UNDEFINED;  // main + reflection colour
    const VkFormat hdrFormat_ = VK_FORMAT_R16G16B16A16_SFLOAT;
    Image shadow_, reflColor_, reflDepth_, hdrColor_, hdrDepth_, offscreen_, dummy_, scatter_;
    Image bloom_[kBloomLevels];
    Image textures_[8];
    VkSampler textureSampler_ = VK_NULL_HANDLE;
    VkRenderPass rpShadow_ = VK_NULL_HANDLE, rpHdr_ = VK_NULL_HANDLE, rpOffscreen_ = VK_NULL_HANDLE, rpSwap_ = VK_NULL_HANDLE;
    VkFramebuffer fbShadow_ = VK_NULL_HANDLE, fbReflection_ = VK_NULL_HANDLE, fbMain_ = VK_NULL_HANDLE, fbOffscreen_ = VK_NULL_HANDLE;
    VkSampler linearSampler_ = VK_NULL_HANDLE, shadowSampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout sceneSetLayout_ = VK_NULL_HANDLE, compositeSetLayout_ = VK_NULL_HANDLE, bloomSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout volumeSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout volumeLayout_ = VK_NULL_HANDLE;
    VkPipeline pVolume_ = VK_NULL_HANDLE;
    VkSampler pointSampler_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    VkDescriptorSet compositeSet_ = VK_NULL_HANDLE;
    VkDescriptorSet bloomSets_[2 * kBloomLevels - 1] = {};
    VkPipelineLayout sceneLayout_ = VK_NULL_HANDLE, compositeLayout_ = VK_NULL_HANDLE, bloomLayout_ = VK_NULL_HANDLE;
    std::vector<VkPipeline> pipelines_;
    std::vector<VkShaderModule> modules_;
    VkPipeline pShadowTerrain_, pShadowMesh_, pShadowBlossom_;
    VkPipeline pTerrain_, pMesh_, pBlossom_, pBlossomDepth_, pBlossomLit_, pPetal_, pGrass_, pWater_, pSky_;
    VkPipeline pCompositeOffscreen_ = VK_NULL_HANDLE, pCompositeSwap_ = VK_NULL_HANDLE;
    VkPipeline pBloomDown_, pBloomUp_;
    VkShaderModule fullscreenVs_ = VK_NULL_HANDLE, compositeFs_ = VK_NULL_HANDLE;
    Buffer terrainVb_, terrainIb_, meshVb_, meshIb_, blossomVb_, grassVb_;
    Frame frames_[kFramesInFlight];
    int slot_ = 0;
    Swapchain swap_;
    int swapEncode_ = 1;
    int swapRotation_ = 0;  // quarter turns applied in the composite shader

    VkShaderModule module(const uint32_t* code, size_t bytes) {
        modules_.push_back(dev_.shader(code, bytes));
        return modules_.back();
    }
    VkPipeline keep(VkPipeline p) {
        pipelines_.push_back(p);
        return p;
    }

    void create_formats() {
        const VkFormatFeatureFlags depthAttach = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
        for (VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D16_UNORM})
            if (dev_.supports(f, depthAttach | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
                depthFormat_ = f;
                break;
            }
        for (VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM})
            if (dev_.supports(f, depthAttach | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
                shadowFormat_ = f;
                break;
            }
        if (!depthFormat_ || !shadowFormat_) throw VkError("no usable depth format");
        // Scene colour targets: packed 32-bit float where it can be rendered to
        // (nearly every GPU), half the bandwidth of RGBA16F; alpha is never used.
        const VkFormatFeatureFlags colorTarget = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                                 VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        sceneColorFormat_ = dev_.supports(VK_FORMAT_B10G11R11_UFLOAT_PACK32, colorTarget) ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : hdrFormat_;
    }

    void create_targets() {
        const VkImageUsageFlags sampledColor = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        shadow_ = dev_.image(kShadowSize, kShadowSize, shadowFormat_,
                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        // Pond reflection at quarter resolution: it is rippled and blurred anyway.
        reflColor_ = dev_.image(width_ / 4, height_ / 4, sceneColorFormat_, sampledColor, VK_IMAGE_ASPECT_COLOR_BIT);
        reflDepth_ = dev_.image(width_ / 4, height_ / 4, depthFormat_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        hdrColor_ = dev_.image(width_, height_, sceneColorFormat_, sampledColor, VK_IMAGE_ASPECT_COLOR_BIT);
        hdrDepth_ = dev_.image(width_, height_, depthFormat_,
                               VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        scatter_ = dev_.image(width_ / 4, height_ / 4, hdrFormat_, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                              VK_IMAGE_ASPECT_COLOR_BIT);
        offscreen_ = dev_.image(width_, height_, VK_FORMAT_R8G8B8A8_UNORM,
                                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        dummy_ = dev_.image(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            VK_IMAGE_ASPECT_COLOR_BIT);
        for (int i = 0; i < kBloomLevels; ++i)
            bloom_[i] = dev_.image(std::max(1u, width_ >> (i + 1)), std::max(1u, height_ >> (i + 1)), hdrFormat_,
                                   VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        // Bloom images live in GENERAL; the dummy texture in SHADER_READ_ONLY.
        dev_.submit_now([&](VkCommandBuffer cmd) {
            image_barrier(cmd, scatter_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            for (auto& b : bloom_)
                image_barrier(cmd, b.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0,
                              VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            image_barrier(cmd, dummy_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue black{};
            VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, dummy_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
            image_barrier(cmd, dummy_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        });

        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 0.f;
        check(vkCreateSampler(dev_.dev, &si, nullptr, &linearSampler_), "vkCreateSampler");
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;
        check(vkCreateSampler(dev_.dev, &si, nullptr, &pointSampler_), "vkCreateSampler");
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.compareEnable = VK_TRUE;
        si.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        check(vkCreateSampler(dev_.dev, &si, nullptr, &shadowSampler_), "vkCreateSampler");
    }

    // Upload the CC0 texture pack: colour maps as sRGB, normal maps as RG8, full mip chains.
    void load_textures() {
        const std::vector<PackedTexture> pack = load_texture_pack();
        const char* order[8] = {"bark_c", "bark_n", "grass_c", "grass_n", "rock_c", "rock_n", "mud_c", "mud_n"};
        // Copy offsets must be a multiple of the texel size; RG8 levels would
        // leave the following RGBA8 texture misaligned, so pad every level.
        auto align = [](size_t v) { return (v + 15) & ~size_t(15); };
        size_t total = 0;
        for (const auto& t : pack)
            for (const auto& l : t.levels) total += align(l.size());
        Buffer staging = dev_.buffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
        size_t offset = 0;
        std::vector<std::vector<VkBufferImageCopy>> copies(8);
        for (int slot = 0; slot < 8; ++slot) {
            const PackedTexture* t = nullptr;
            for (const auto& candidate : pack)
                if (candidate.name == order[slot]) t = &candidate;
            if (!t) throw VkError(std::string("texture pack is missing ") + order[slot]);
            const VkFormat fmt = t->channels == 3 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8_UNORM;
            textures_[slot] = dev_.image(t->width, t->height, fmt, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                         VK_IMAGE_ASPECT_COLOR_BIT, t->mips);
            for (uint32_t m = 0; m < t->mips; ++m) {
                std::memcpy(static_cast<uint8_t*>(staging.mapped) + offset, t->levels[m].data(), t->levels[m].size());
                VkBufferImageCopy c{};
                c.bufferOffset = offset;
                c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
                c.imageExtent = {std::max(1u, t->width >> m), std::max(1u, t->height >> m), 1};
                copies[slot].push_back(c);
                offset += align(t->levels[m].size());
            }
        }
        dev_.submit_now([&](VkCommandBuffer cmd) {
            for (int slot = 0; slot < 8; ++slot) {
                VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = textures_[slot].image;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, static_cast<uint32_t>(copies[slot].size()), 0, 1};
                b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
                vkCmdCopyBufferToImage(cmd, staging.buffer, textures_[slot].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       static_cast<uint32_t>(copies[slot].size()), copies[slot].data());
                b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            }
        });
        dev_.destroy(staging);
        // Trilinear, no anisotropy: anisotropic filtering is optional in Vulkan
        // and would make GPUs do different amounts of work.
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.maxLod = VK_LOD_CLAMP_NONE;
        check(vkCreateSampler(dev_.dev, &si, nullptr, &textureSampler_), "vkCreateSampler");
    }

    VkFramebuffer framebuffer(VkRenderPass rp, std::initializer_list<VkImageView> views, uint32_t w, uint32_t h) {
        std::vector<VkImageView> v(views);
        VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        ci.renderPass = rp;
        ci.attachmentCount = static_cast<uint32_t>(v.size());
        ci.pAttachments = v.data();
        ci.width = w;
        ci.height = h;
        ci.layers = 1;
        VkFramebuffer fb;
        check(vkCreateFramebuffer(dev_.dev, &ci, nullptr, &fb), "vkCreateFramebuffer");
        return fb;
    }

    void create_render_passes() {
        rpShadow_ = make_render_pass(dev_.dev, VK_FORMAT_UNDEFINED, VK_IMAGE_LAYOUT_UNDEFINED, shadowFormat_,
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, true);
        rpHdr_ = make_render_pass(dev_.dev, sceneColorFormat_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, depthFormat_,
                                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, true);
        rpOffscreen_ = make_render_pass(dev_.dev, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                        VK_FORMAT_UNDEFINED, VK_IMAGE_LAYOUT_UNDEFINED, false);
        fbShadow_ = framebuffer(rpShadow_, {shadow_.view}, kShadowSize, kShadowSize);
        fbReflection_ = framebuffer(rpHdr_, {reflColor_.view, reflDepth_.view}, width_ / 4, height_ / 4);
        fbMain_ = framebuffer(rpHdr_, {hdrColor_.view, hdrDepth_.view}, width_, height_);
        fbOffscreen_ = framebuffer(rpOffscreen_, {offscreen_.view}, width_, height_);
    }

    VkDescriptorSetLayout set_layout(std::initializer_list<VkDescriptorSetLayoutBinding> bindings) {
        std::vector<VkDescriptorSetLayoutBinding> b(bindings);
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = static_cast<uint32_t>(b.size());
        ci.pBindings = b.data();
        VkDescriptorSetLayout l;
        check(vkCreateDescriptorSetLayout(dev_.dev, &ci, nullptr, &l), "vkCreateDescriptorSetLayout");
        return l;
    }

    VkPipelineLayout pipeline_layout(VkDescriptorSetLayout set, VkShaderStageFlags pushStages, uint32_t pushBytes) {
        VkPushConstantRange range{pushStages, 0, pushBytes};
        VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = 1;
        ci.pSetLayouts = &set;
        ci.pushConstantRangeCount = 1;
        ci.pPushConstantRanges = &range;
        VkPipelineLayout l;
        check(vkCreatePipelineLayout(dev_.dev, &ci, nullptr, &l), "vkCreatePipelineLayout");
        return l;
    }

    VkDescriptorSet allocate(VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descPool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkDescriptorSet s;
        check(vkAllocateDescriptorSets(dev_.dev, &ai, &s), "vkAllocateDescriptorSets");
        return s;
    }

    void write_image(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkSampler sampler, VkImageView view,
                     VkImageLayout layout) {
        VkDescriptorImageInfo info{sampler, view, layout};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = type;
        w.pImageInfo = &info;
        vkUpdateDescriptorSets(dev_.dev, 1, &w, 0, nullptr);
    }

    void create_descriptors() {
        const VkShaderStageFlags vf = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        {
            std::vector<VkDescriptorSetLayoutBinding> b = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vf, nullptr}};
            for (uint32_t i = 1; i <= 10; ++i)
                b.push_back({i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
            VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            ci.bindingCount = static_cast<uint32_t>(b.size());
            ci.pBindings = b.data();
            check(vkCreateDescriptorSetLayout(dev_.dev, &ci, nullptr, &sceneSetLayout_), "vkCreateDescriptorSetLayout");
        }
        compositeSetLayout_ = set_layout({{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                          {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                          {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}});
        volumeSetLayout_ = set_layout({{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                       {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                       {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                       {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}});
        bloomSetLayout_ = set_layout({{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                      {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}});
        sceneLayout_ = pipeline_layout(sceneSetLayout_, vf, sizeof(PushScene));
        compositeLayout_ = pipeline_layout(compositeSetLayout_, VK_SHADER_STAGE_FRAGMENT_BIT, 28);
        bloomLayout_ = pipeline_layout(bloomSetLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 4);
        volumeLayout_ = pipeline_layout(volumeSetLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 4);

        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8},
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 96},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 20}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 32;
        pi.poolSizeCount = 3;
        pi.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(dev_.dev, &pi, nullptr, &descPool_), "vkCreateDescriptorPool");

        compositeSet_ = allocate(compositeSetLayout_);
        write_image(compositeSet_, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, linearSampler_, hdrColor_.view,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        write_image(compositeSet_, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, linearSampler_, bloom_[0].view,
                    VK_IMAGE_LAYOUT_GENERAL);
        write_image(compositeSet_, 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, linearSampler_, scatter_.view,
                    VK_IMAGE_LAYOUT_GENERAL);
        // Down chain: HDR -> bloom0 -> ... -> bloom5; up chain: bloom5 -> bloom4 ... -> bloom0.
        for (int i = 0; i < kBloomLevels; ++i) {
            VkDescriptorSet s = allocate(bloomSetLayout_);
            if (i == 0)
                write_image(s, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, linearSampler_, hdrColor_.view,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            else
                write_image(s, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, linearSampler_, bloom_[i - 1].view,
                            VK_IMAGE_LAYOUT_GENERAL);
            write_image(s, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_NULL_HANDLE, bloom_[i].view, VK_IMAGE_LAYOUT_GENERAL);
            bloomSets_[i] = s;
        }
        for (int i = kBloomLevels - 2; i >= 0; --i) {
            VkDescriptorSet s = allocate(bloomSetLayout_);
            write_image(s, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, linearSampler_, bloom_[i + 1].view,
                        VK_IMAGE_LAYOUT_GENERAL);
            write_image(s, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_NULL_HANDLE, bloom_[i].view, VK_IMAGE_LAYOUT_GENERAL);
            bloomSets_[kBloomLevels + (kBloomLevels - 2 - i)] = s;
        }
    }

    void create_pipelines() {
#define SPV(name) module(name, sizeof(name))
        VkShaderModule terrainVs = SPV(spv_terrain_vert), terrainFs = SPV(spv_terrain_frag);
        VkShaderModule meshVs = SPV(spv_mesh_vert), meshFs = SPV(spv_mesh_frag);
        VkShaderModule blossomVs = SPV(spv_blossom_vert), blossomFs = SPV(spv_blossom_frag);
        VkShaderModule blossomDepthFs = SPV(spv_blossom_depth_frag), blossomLitFs = SPV(spv_blossom_lit_frag);
        VkShaderModule blossomShadowFs = SPV(spv_blossom_shadow_frag), petalVs = SPV(spv_petal_vert);
        VkShaderModule grassVs = SPV(spv_grass_vert), grassFs = SPV(spv_grass_frag);
        VkShaderModule waterVs = SPV(spv_water_vert), waterFs = SPV(spv_water_frag);
        fullscreenVs_ = SPV(spv_fullscreen_vert);
        VkShaderModule skyFs = SPV(spv_sky_frag);
        compositeFs_ = SPV(spv_composite_frag);
        VkShaderModule bloomDown = SPV(spv_bloom_down_comp), bloomUp = SPV(spv_bloom_up_comp);
        VkShaderModule volume = SPV(spv_volumetric_comp);
#undef SPV

        PipelineDesc terrain;
        terrain.vs = terrainVs;
        terrain.fs = terrainFs;
        terrain.bindings = {{0, sizeof(TerrainVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
        terrain.attributes = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12}};
        terrain.layout = sceneLayout_;
        terrain.renderPass = rpHdr_;

        PipelineDesc mesh = terrain;
        mesh.vs = meshVs;
        mesh.fs = meshFs;
        mesh.bindings = {{0, sizeof(MeshVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
        mesh.attributes = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
                           {2, 0, VK_FORMAT_R32G32_SFLOAT, 24}, {3, 0, VK_FORMAT_R32_SFLOAT, 32}};

        PipelineDesc blossom = terrain;
        blossom.vs = blossomVs;
        blossom.fs = blossomFs;
        blossom.bindings = {{0, sizeof(BlossomInstance), VK_VERTEX_INPUT_RATE_INSTANCE}};
        blossom.attributes = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
                              {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32}};

        PipelineDesc procedural = terrain;
        procedural.bindings.clear();
        procedural.attributes.clear();

        PipelineDesc petal = procedural;
        petal.vs = petalVs;
        petal.fs = blossomFs;
        PipelineDesc grass = procedural;
        grass.vs = grassVs;
        grass.fs = grassFs;
        grass.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        grass.bindings = {{0, sizeof(GrassInstance), VK_VERTEX_INPUT_RATE_INSTANCE}};
        grass.attributes = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16}};
        PipelineDesc water = procedural;
        water.vs = waterVs;
        water.fs = waterFs;
        PipelineDesc sky = procedural;
        sky.vs = fullscreenVs_;
        sky.fs = skyFs;
        sky.depthWrite = false;

        pTerrain_ = keep(make_pipeline(dev_.dev, terrain));
        pMesh_ = keep(make_pipeline(dev_.dev, mesh));
        pBlossom_ = keep(make_pipeline(dev_.dev, blossom));
        PipelineDesc blossomDepth = blossom;
        blossomDepth.fs = blossomDepthFs;
        blossomDepth.colorWrite = false;
        pBlossomDepth_ = keep(make_pipeline(dev_.dev, blossomDepth));
        PipelineDesc blossomLit = blossom;
        blossomLit.fs = blossomLitFs;
        blossomLit.depthCompare = VK_COMPARE_OP_EQUAL;
        blossomLit.depthWrite = false;
        pBlossomLit_ = keep(make_pipeline(dev_.dev, blossomLit));
        pPetal_ = keep(make_pipeline(dev_.dev, petal));
        pGrass_ = keep(make_pipeline(dev_.dev, grass));
        pWater_ = keep(make_pipeline(dev_.dev, water));
        pSky_ = keep(make_pipeline(dev_.dev, sky));

        for (PipelineDesc* d : {&terrain, &mesh, &blossom}) {
            d->renderPass = rpShadow_;
            d->hasColor = false;
            d->depthBias = true;
        }
        terrain.fs = VK_NULL_HANDLE;
        mesh.fs = VK_NULL_HANDLE;
        blossom.fs = blossomShadowFs;
        pShadowTerrain_ = keep(make_pipeline(dev_.dev, terrain));
        pShadowMesh_ = keep(make_pipeline(dev_.dev, mesh));
        pShadowBlossom_ = keep(make_pipeline(dev_.dev, blossom));

        pCompositeOffscreen_ = keep(make_composite_pipeline(rpOffscreen_));

        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.pName = "main";
        ci.layout = bloomLayout_;
        ci.stage.module = bloomDown;
        check(vkCreateComputePipelines(dev_.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pBloomDown_), "vkCreateComputePipelines");
        keep(pBloomDown_);
        ci.stage.module = bloomUp;
        check(vkCreateComputePipelines(dev_.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pBloomUp_), "vkCreateComputePipelines");
        keep(pBloomUp_);
        ci.layout = volumeLayout_;
        ci.stage.module = volume;
        check(vkCreateComputePipelines(dev_.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pVolume_), "vkCreateComputePipelines");
        keep(pVolume_);
    }

    VkPipeline make_composite_pipeline(VkRenderPass rp) {
        PipelineDesc c;
        c.vs = fullscreenVs_;
        c.fs = compositeFs_;
        c.depthTest = false;
        c.depthWrite = false;
        c.layout = compositeLayout_;
        c.renderPass = rp;
        return make_pipeline(dev_.dev, c);
    }

    void upload_geometry() {
        const VkBufferUsageFlags vb = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, ib = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        terrainVb_ = dev_.upload(geo_.terrainVertices.data(), geo_.terrainVertices.size() * sizeof(TerrainVertex), vb);
        terrainIb_ = dev_.upload(geo_.terrainIndices.data(), geo_.terrainIndices.size() * sizeof(uint32_t), ib);
        meshVb_ = dev_.upload(geo_.meshVertices.data(), geo_.meshVertices.size() * sizeof(MeshVertex), vb);
        meshIb_ = dev_.upload(geo_.meshIndices.data(), geo_.meshIndices.size() * sizeof(uint32_t), ib);
        blossomVb_ = dev_.upload(geo_.blossoms.data(), geo_.blossoms.size() * sizeof(BlossomInstance), vb);
        grassVb_ = dev_.upload(geo_.grass.data(), geo_.grass.size() * sizeof(GrassInstance), vb);
    }

    void create_frame_resources() {
        for (auto& f : frames_) {
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            ai.commandPool = dev_.pool;
            ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ai.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(dev_.dev, &ai, &f.cmd), "vkAllocateCommandBuffers");
            check(vkAllocateCommandBuffers(dev_.dev, &ai, &f.presentCmd), "vkAllocateCommandBuffers");
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            check(vkCreateFence(dev_.dev, &fi, nullptr, &f.fence), "vkCreateFence");
            VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            check(vkCreateSemaphore(dev_.dev, &si, nullptr, &f.imageReady), "vkCreateSemaphore");
            if (dev_.timestampBits > 0 && dev_.props.limits.timestampPeriod > 0.f) {
                VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
                qi.queryCount = kStamps;
                check(vkCreateQueryPool(dev_.dev, &qi, nullptr, &f.queries), "vkCreateQueryPool");
            }
            for (int v = 0; v < 2; ++v) {
                f.ubo[v] = dev_.buffer(sizeof(SceneUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true);
                f.set[v] = allocate(sceneSetLayout_);
                VkDescriptorBufferInfo bufInfo{f.ubo[v].buffer, 0, sizeof(SceneUniforms)};
                VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w.dstSet = f.set[v];
                w.dstBinding = 0;
                w.descriptorCount = 1;
                w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                w.pBufferInfo = &bufInfo;
                vkUpdateDescriptorSets(dev_.dev, 1, &w, 0, nullptr);
                write_image(f.set[v], 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, shadowSampler_, shadow_.view,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
                write_image(f.set[v], 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, linearSampler_,
                            v == 0 ? dummy_.view : reflColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                for (uint32_t t = 0; t < 8; ++t)
                    write_image(f.set[v], 3 + t, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, textureSampler_, textures_[t].view,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            f.volumeSet = allocate(volumeSetLayout_);
            VkDescriptorBufferInfo mainUbo{f.ubo[1].buffer, 0, sizeof(SceneUniforms)};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = f.volumeSet;
            w.dstBinding = 0;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            w.pBufferInfo = &mainUbo;
            vkUpdateDescriptorSets(dev_.dev, 1, &w, 0, nullptr);
            write_image(f.volumeSet, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, shadowSampler_, shadow_.view,
                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
            write_image(f.volumeSet, 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, pointSampler_, hdrDepth_.view,
                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
            write_image(f.volumeSet, 3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_NULL_HANDLE, scatter_.view, VK_IMAGE_LAYOUT_GENERAL);
        }
    }

    // ---- swapchain ----
    void create_swapchain() {
        VkSurfaceCapabilitiesKHR caps;
        check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(dev_.phys, surface_, &caps), "surface caps");
        uint32_t n = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(dev_.phys, surface_, &n, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(n);
        vkGetPhysicalDeviceSurfaceFormatsKHR(dev_.phys, surface_, &n, formats.data());
        VkSurfaceFormatKHR chosen = formats[0];
        for (const auto& f : formats)
            if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
                f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosen = f;
                break;
            }
        swapEncode_ = (chosen.format == VK_FORMAT_B8G8R8A8_SRGB || chosen.format == VK_FORMAT_R8G8B8A8_SRGB) ? 0 : 1;
        vkGetPhysicalDeviceSurfacePresentModesKHR(dev_.phys, surface_, &n, nullptr);
        std::vector<VkPresentModeKHR> modes(n);
        vkGetPhysicalDeviceSurfacePresentModesKHR(dev_.phys, surface_, &n, modes.data());
        swap_.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        for (VkPresentModeKHR want : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
            if (std::find(modes.begin(), modes.end(), want) != modes.end()) {
                swap_.presentMode = want;
                break;
            }
        swap_.extent = caps.currentExtent;
        if (swap_.extent.width == 0xFFFFFFFFu) swap_.extent = {width_, height_};
        if (swap_.extent.width == 0 || swap_.extent.height == 0) swap_.extent = {width_, height_};
        // Phones report the panel's native (portrait) size and the current rotation.
        // Pre-rotate: keep that transform and turn the image in the composite shader,
        // so the compositor scans the buffer out directly instead of rotating it.
        VkSurfaceTransformFlagBitsKHR transform = caps.currentTransform;
        switch (transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: swapRotation_ = 1; break;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: swapRotation_ = 2; break;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: swapRotation_ = 3; break;
        case VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR: swapRotation_ = 0; break;
        default:
            swapRotation_ = 0;
            if (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        }
        uint32_t count = std::max(caps.minImageCount + 1, 3u);
        if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
        VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        ci.surface = surface_;
        ci.minImageCount = count;
        ci.imageFormat = chosen.format;
        ci.imageColorSpace = chosen.colorSpace;
        ci.imageExtent = swap_.extent;
        ci.imageArrayLayers = 1;
        ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ci.preTransform = transform;
        ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        ci.presentMode = swap_.presentMode;
        ci.clipped = VK_TRUE;
        check(vkCreateSwapchainKHR(dev_.dev, &ci, nullptr, &swap_.handle), "vkCreateSwapchainKHR");
        swap_.format = chosen.format;
        vkGetSwapchainImagesKHR(dev_.dev, swap_.handle, &n, nullptr);
        swap_.images.resize(n);
        vkGetSwapchainImagesKHR(dev_.dev, swap_.handle, &n, swap_.images.data());
        if (!rpSwap_) {
            rpSwap_ = make_render_pass(dev_.dev, swap_.format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_FORMAT_UNDEFINED,
                                       VK_IMAGE_LAYOUT_UNDEFINED, false);
            pCompositeSwap_ = keep(make_composite_pipeline(rpSwap_));
        }
        for (VkImage img : swap_.images) {
            swap_.views.push_back(dev_.view(img, swap_.format, VK_IMAGE_ASPECT_COLOR_BIT));
            swap_.framebuffers.push_back(framebuffer(rpSwap_, {swap_.views.back()}, swap_.extent.width, swap_.extent.height));
            VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VkSemaphore s;
            check(vkCreateSemaphore(dev_.dev, &si, nullptr, &s), "vkCreateSemaphore");
            swap_.renderDone.push_back(s);
        }
    }

    void destroy_swapchain() {
        for (VkFramebuffer fb : swap_.framebuffers) vkDestroyFramebuffer(dev_.dev, fb, nullptr);
        for (VkImageView v : swap_.views) vkDestroyImageView(dev_.dev, v, nullptr);
        for (VkSemaphore s : swap_.renderDone) vkDestroySemaphore(dev_.dev, s, nullptr);
        if (swap_.handle) vkDestroySwapchainKHR(dev_.dev, swap_.handle, nullptr);
        const VkPresentModeKHR mode = swap_.presentMode;
        swap_ = Swapchain{};
        swap_.presentMode = mode;
    }

    void recreate_swapchain() {
        vkDeviceWaitIdle(dev_.dev);
        destroy_swapchain();
        create_swapchain();
        // Acquire semaphores may be left signaled after an out-of-date acquire.
        for (auto& f : frames_) {
            vkDestroySemaphore(dev_.dev, f.imageReady, nullptr);
            VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            check(vkCreateSemaphore(dev_.dev, &si, nullptr, &f.imageReady), "vkCreateSemaphore");
        }
    }

    // ---- per frame ----
    void update_uniforms(Frame& f, double sceneFrame) {
        const float time = static_cast<float>(sceneFrame / 60.0);
        const float loop = static_cast<float>(std::fmod(sceneFrame, static_cast<double>(kLoopFrames)) / kLoopFrames);
        const float ang = 0.6f + loop * 2.f * 3.14159265f;
        // Orbit a point between the tree and the pond so both stay in frame.
        const float radius = 13.5f + 2.5f * std::sin(loop * 4.f * 3.14159265f);
        const float base = geo_.treeBase[1];
        const Vec3 center = {3.f, 0.f, 2.f};
        const Vec3 eye = {center.x + std::cos(ang) * radius, base + 3.0f + 1.3f * std::sin(loop * 2.f * 3.14159265f + 1.f),
                          center.z + std::sin(ang) * radius};
        const Vec3 target = {1.8f, base + 4.4f, 1.2f};
        const Mat4 view = look_at(eye, target, {0, 1, 0});
        const Mat4 proj = perspective(0.85f, static_cast<float>(width_) / static_cast<float>(height_), 0.1f, 600.f);
        Mat4 mirror = identity();
        mirror.m[5] = -1.f;  // reflect across the water plane y = 0

        const Vec3 sun = norm3({-0.55f, 0.24f, -0.80f});
        const Vec3 lightCenter = {2.f, base + 3.f, 2.f};
        const Mat4 lightView = look_at({lightCenter.x + sun.x * 80.f, lightCenter.y + sun.y * 80.f, lightCenter.z + sun.z * 80.f},
                                       lightCenter, {0, 1, 0});
        const Mat4 lightProj = ortho(-34.f, 34.f, -34.f, 34.f, 1.f, 200.f);

        for (int v = 0; v < 2; ++v) {
            SceneUniforms u{};
            const bool reflection = v == 0;
            u.viewProj = reflection ? mul(proj, mul(view, mirror)) : mul(proj, view);
            u.invViewProj = inverse(u.viewProj);
            u.lightViewProj = mul(lightProj, lightView);
            u.camPos[0] = eye.x;
            u.camPos[1] = reflection ? -eye.y : eye.y;
            u.camPos[2] = eye.z;
            u.sunDir[0] = sun.x;
            u.sunDir[1] = sun.y;
            u.sunDir[2] = sun.z;
            u.sunColor[0] = 3.1f;
            u.sunColor[1] = 2.2f;
            u.sunColor[2] = 1.45f;
            u.misc[0] = time;
            u.misc[1] = static_cast<float>(sceneFrame);
            u.misc[2] = reflection ? 1.f : 0.f;
            const uint32_t w = width_, h = height_;
            u.screen[0] = static_cast<float>(w);
            u.screen[1] = static_cast<float>(h);
            u.screen[2] = 1.f / static_cast<float>(width_);
            u.screen[3] = 1.f / static_cast<float>(height_);
            std::memcpy(f.ubo[v].mapped, &u, sizeof(u));
        }
    }

    void stamp(VkCommandBuffer cmd, Frame& f, uint32_t index) {
        if (f.queries) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.queries, index);
    }

    void collect_timestamps(Frame& f) {
        if (!f.queriesPending) return;
        f.queriesPending = false;
        uint64_t t[kStamps];
        if (vkGetQueryPoolResults(dev_.dev, f.queries, 0, kStamps, sizeof(t), t, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
            return;
        const uint64_t mask = dev_.timestampBits >= 64 ? ~0ull : ((1ull << dev_.timestampBits) - 1);
        const double toMs = dev_.props.limits.timestampPeriod * 1e-6;
        for (int i = 0; i < kStamps - 1; ++i) passSum_[i] += static_cast<double>((t[i + 1] - t[i]) & mask) * toMs;
        ++passSamples_;
    }

    void push(VkCommandBuffer cmd, int pass, int shape) {
        PushScene p{pass, shape};
        vkCmdPushConstants(cmd, sceneLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(p), &p);
    }

    void draw_terrain(VkCommandBuffer cmd, VkPipeline p) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &terrainVb_.buffer, &off);
        vkCmdBindIndexBuffer(cmd, terrainIb_.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, static_cast<uint32_t>(geo_.terrainIndices.size()), 1, 0, 0, 0);
    }
    void draw_mesh(VkCommandBuffer cmd, VkPipeline p) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &meshVb_.buffer, &off);
        vkCmdBindIndexBuffer(cmd, meshIb_.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, static_cast<uint32_t>(geo_.meshIndices.size()), 1, 0, 0, 0);
    }
    void draw_grass(VkCommandBuffer cmd) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pGrass_);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &grassVb_.buffer, &off);
        vkCmdDraw(cmd, 5, static_cast<uint32_t>(geo_.grass.size()), 0, 0);
    }
    void draw_blossoms(VkCommandBuffer cmd, VkPipeline p) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &blossomVb_.buffer, &off);
        vkCmdDraw(cmd, 6, static_cast<uint32_t>(geo_.blossoms.size()), 0, 0);
    }

    void begin_pass(VkCommandBuffer cmd, VkRenderPass rp, VkFramebuffer fb, uint32_t w, uint32_t h, bool hasColor) {
        VkClearValue clears[2];
        clears[0].color = {{0.f, 0.f, 0.f, 1.f}};
        clears[1].depthStencil = {1.f, 0};
        if (!hasColor) clears[0].depthStencil = {1.f, 0};
        VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass = rp;
        bi.framebuffer = fb;
        bi.renderArea = {{0, 0}, {w, h}};
        bi.clearValueCount = hasColor ? 2 : 1;
        bi.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
        set_viewport(cmd, w, h);
    }

    void record_scene(VkCommandBuffer cmd, Frame& f, int frame) {
        (void)frame;
        // 1. Sun shadow map.
        begin_pass(cmd, rpShadow_, fbShadow_, kShadowSize, kShadowSize, false);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sceneLayout_, 0, 1, &f.set[1], 0, nullptr);
        push(cmd, 0, 0);
        draw_terrain(cmd, pShadowTerrain_);
        draw_mesh(cmd, pShadowMesh_);
        draw_blossoms(cmd, pShadowBlossom_);
        vkCmdEndRenderPass(cmd);
        stamp(cmd, f, 1);

        // 2. Planar reflection for the pond (full resolution, mirrored camera).
        begin_pass(cmd, rpHdr_, fbReflection_, width_ / 4, height_ / 4, true);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sceneLayout_, 0, 1, &f.set[0], 0, nullptr);
        push(cmd, 1, 0);
        draw_terrain(cmd, pTerrain_);
        draw_mesh(cmd, pMesh_);
        draw_blossoms(cmd, pBlossom_);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pSky_);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
        stamp(cmd, f, 2);

        // 3. Main HDR pass.
        begin_pass(cmd, rpHdr_, fbMain_, width_, height_, true);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sceneLayout_, 0, 1, &f.set[1], 0, nullptr);
        push(cmd, 2, 0);
        // Alpha-tested draws (discard) last: they turn off early depth rejection.
        draw_mesh(cmd, pMesh_);
        draw_grass(cmd);
        draw_terrain(cmd, pTerrain_);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pWater_);
        vkCmdDraw(cmd, 6, 1, 0, 0);
        // Flowers: depth-only shape test, then lit once per visible pixel (EQUAL).
        draw_blossoms(cmd, pBlossomDepth_);
        draw_blossoms(cmd, pBlossomLit_);
        push(cmd, 2, 1);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pPetal_);
        vkCmdDraw(cmd, 6, kPetalCount, 0, 0);
        push(cmd, 2, 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pSky_);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
        stamp(cmd, f, 3);

        // 4. Bloom: downsample chain then additive upsample (compute).
        memory_barrier(cmd, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pVolume_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, volumeLayout_, 0, 1, &f.volumeSet, 0, nullptr);
        vkCmdDispatch(cmd, (scatter_.width + 7) / 8, (scatter_.height + 7) / 8, 1);
        stamp(cmd, f, 4);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pBloomDown_);
        for (int i = 0; i < kBloomLevels; ++i) {
            const int32_t prefilter = i == 0 ? 1 : 0;
            vkCmdPushConstants(cmd, bloomLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &prefilter);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bloomLayout_, 0, 1, &bloomSets_[i], 0, nullptr);
            vkCmdDispatch(cmd, (bloom_[i].width + 7) / 8, (bloom_[i].height + 7) / 8, 1);
            memory_barrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pBloomUp_);
        for (int k = 0; k < kBloomLevels - 1; ++k) {
            const int level = kBloomLevels - 2 - k;
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bloomLayout_, 0, 1, &bloomSets_[kBloomLevels + k], 0, nullptr);
            vkCmdDispatch(cmd, (bloom_[level].width + 7) / 8, (bloom_[level].height + 7) / 8, 1);
            memory_barrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
        stamp(cmd, f, 5);
    }

    void record_composite(VkCommandBuffer cmd, VkRenderPass rp, VkFramebuffer fb, VkExtent2D extent, int encode, int frame,
                          float overlayFps) {
        begin_pass(cmd, rp, fb, extent.width, extent.height, false);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, rp == rpSwap_ ? pCompositeSwap_ : pCompositeOffscreen_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compositeLayout_, 0, 1, &compositeSet_, 0, nullptr);
        struct {
            int32_t encode, frame;
            float fps;
            int32_t showFps;
            float targetWidth, targetHeight;
            int32_t rotation;
        } pc{encode, frame, overlayFps, overlayFps >= 0.f ? 1 : 0, static_cast<float>(extent.width),
             static_cast<float>(extent.height), rp == rpSwap_ ? swapRotation_ : 0};
        vkCmdPushConstants(cmd, compositeLayout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
    }
};

// Offscreen frames sample the animation loop with a golden-ratio sequence:
// after any number of frames the camera positions are spread evenly over the
// loop, so a slow GPU (few frames) and a fast GPU (many frames) measure the
// same average scene cost. Onscreen plays the loop smoothly instead, at 30
// scene frames per second independent of frame rate, so one loop is 20 s.
double scene_frame_for(uint64_t n, bool onscreen, double elapsedSeconds) {
    if (onscreen) return elapsedSeconds * 30.0;  // half speed: one calm 20 s flight
    const double golden = 0.6180339887498949;
    const double f = std::fmod(static_cast<double>(n) * golden, 1.0);
    return std::floor(f * kLoopFrames);
}

std::string run_scene(int deviceIndex, int width, int height, int warmupMs, int durationMs, bool onscreen,
                      void* native, const char* dumpPath) {
    g_progress = 0;
    g_cancel = false;
    width = std::max(64, std::min(7680, width)) & ~1;
    height = std::max(64, std::min(4320, height)) & ~1;
    warmupMs = std::max(0, std::min(10000, warmupMs));
    durationMs = std::max(1000, std::min(120000, durationMs));

    std::unique_ptr<Window> window;
    if (onscreen) window = make_window(width, height, native);
    Instance instance(window ? window->surface_extension() : nullptr);
    const auto devices = instance.devices();
    if (devices.empty()) throw VkError("no Vulkan 1.1 GPU found");
    if (deviceIndex < 0) deviceIndex = default_device(devices);
    if (deviceIndex >= static_cast<int>(devices.size())) throw VkError("invalid device index");

    VkSurfaceKHR surface = window ? window->create_surface(instance.handle) : VK_NULL_HANDLE;
    std::string result;
    {
        Device device(devices[static_cast<size_t>(deviceIndex)], surface);
        SakuraRenderer renderer(device, static_cast<uint32_t>(width), static_cast<uint32_t>(height), surface);

        uint64_t n = 0;
        bool closed = false;
        const auto runStart = Clock::now();
        auto overlayStart = runStart;
        uint64_t overlayFrames = 0;
        float overlayFps = 0.f;
        auto frame = [&]() {
            if (window && !window->pump()) {
                closed = true;
                return false;
            }
            const auto now = Clock::now();
            const double elapsed = std::chrono::duration<double>(now - runStart).count();
            // Onscreen fps counter, refreshed twice a second.
            ++overlayFrames;
            const double window = std::chrono::duration<double>(now - overlayStart).count();
            if (window >= 0.5) {
                overlayFps = static_cast<float>(overlayFrames / window);
                overlayFrames = 0;
                overlayStart = now;
            }
            renderer.render(scene_frame_for(n++, onscreen, elapsed), onscreen, onscreen ? overlayFps : -1.f);
            return true;
        };

        const auto warmStart = Clock::now();
        const auto warmEnd = warmStart + std::chrono::milliseconds(warmupMs);
        const double totalMs = warmupMs + durationMs;
        while (Clock::now() < warmEnd && !g_cancel) {
            if (!frame()) break;
            g_progress = static_cast<int>(1000.0 * std::chrono::duration<double, std::milli>(Clock::now() - warmStart).count() / totalMs);
        }
        renderer.wait_idle();
        renderer.reset_timing();
        n = 0;
        uint64_t frames = 0;
        const auto start = Clock::now();
        const auto end = start + std::chrono::milliseconds(durationMs);
        while (!closed && !g_cancel && Clock::now() < end) {
            if (!frame()) break;
            ++frames;
            g_progress = static_cast<int>(1000.0 * (warmupMs + std::chrono::duration<double, std::milli>(Clock::now() - start).count()) / totalMs);
        }
        renderer.wait_idle();
        renderer.collect_pending();
        const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
        if (dumpPath && dumpPath[0]) {
            // INS_GPU_DUMP_FRAMES=a,b,c writes one image per frame (development aid).
            const char* list = std::getenv("INS_GPU_DUMP_FRAMES");
            if (list && list[0]) {
                std::string spec(list);
                size_t pos = 0;
                while (pos <= spec.size()) {
                    const size_t comma = spec.find(',', pos);
                    const std::string item = spec.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                    if (!item.empty()) renderer.dump((std::string(dumpPath) + "." + item + ".ppm").c_str(), std::atoi(item.c_str()));
                    if (comma == std::string::npos) break;
                    pos = comma + 1;
                }
            } else {
                renderer.dump(dumpPath, kDumpFrame);
            }
        }
        g_progress = 1000;

        const bool cancelled = g_cancel.load();
        const double fps = seconds > 0.0 ? static_cast<double>(frames) / seconds : 0.0;
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        o << "{\"ok\":" << ((!closed && !cancelled && frames > 0) ? "true" : "false")
          << ",\"test\":\"sakura\",\"api\":\"vulkan\",\"scoreVersion\":\"" << INS_GPU_SCORE_VERSION << "\""
          << ",\"mode\":\"" << (onscreen ? "onscreen" : "offscreen") << "\""
          << ",\"comparable\":" << (onscreen ? "false" : "true")
          << ",\"presentMode\":\"" << (onscreen ? renderer.present_mode_name() : "none") << "\""
          << ",\"width\":" << width << ",\"height\":" << height
          << ",\"warmupMs\":" << warmupMs << ",\"durationMs\":" << durationMs
          << ",\"frames\":" << frames << ",\"seconds\":" << seconds << ",\"fps\":" << fps
          << ",\"throughput\":" << fps << ",\"unit\":\"frames/s\",\"name\":\"Sakura scene\""
          << ",\"frameTimeMs\":" << (fps > 0 ? 1000.0 / fps : 0.0)
          << ",\"sceneColorFormat\":\"" << renderer.scene_color_format() << "\""
          << ",\"passMs\":" << renderer.pass_json()
          << ",\"cpuWaitMs\":" << (onscreen ? renderer.wait_json() : std::string("{}"))
          << ",\"blossoms\":" << renderer.blossom_count() << ",\"grassBlades\":" << renderer.grass_count()
          << ",\"fallingPetals\":" << kPetalCount << ",\"meshTriangles\":" << renderer.triangle_count()
          << ",\"validation\":" << (instance.validation ? "true" : "false")
          << ",\"device\":" << device_json(devices[static_cast<size_t>(deviceIndex)], deviceIndex)
          << ",\"error\":\"" << (closed ? "window_closed" : (cancelled ? "cancelled" : "")) << "\"}";
        result = o.str();
    }
    if (surface) vkDestroySurfaceKHR(instance.handle, surface, nullptr);
    return result;
}

#include "synthetic_tests.inc"

// Reference throughputs: a stock Galaxy S24 Ultra (Snapdragon 8 Gen 3 for
// Galaxy, Adreno 750) scores 1000 on every test. Mean of three full suite
// runs, each from a cool start; throttling during the suite is part of the
// result, as on every other device. 2026-12-13.
const double kGpuReference[kTestCount] = {
    894.6e6,  // geometry: triangles/s
    73.37e9,  // texture & fill: texels/s
    189.5e6,  // shader math: pixels/s
    21.11e9,  // compute: interactions/s
    128.6e9,  // bandwidth: bytes/s
    95.76,    // Sakura scene: frames/s at 1920x1080
};

char* dup(const std::string& s) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (out) std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

} // namespace
} // namespace insgpu

extern "C" {

char* ins_gpu_get_info(void) {
    using namespace insgpu;
    try {
        Instance instance(nullptr);
        const auto devices = instance.devices();
        std::string s = "{\"ok\":true,\"api\":\"vulkan\",\"loaderVersion\":\"";
        const uint32_t v = volkGetInstanceVersion();
        s += std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." +
             std::to_string(VK_API_VERSION_PATCH(v)) + "\",\"defaultDevice\":" + std::to_string(default_device(devices)) +
             ",\"devices\":[";
        for (size_t i = 0; i < devices.size(); ++i) s += (i ? "," : "") + device_json(devices[i], static_cast<int>(i));
        return dup(s + "]}");
    } catch (const std::exception& e) {
        return dup(std::string("{\"ok\":false,\"api\":\"vulkan\",\"devices\":[],\"error\":\"") + json_escape(e.what()) + "\"}");
    }
}

char* ins_gpu_run_scene(int device, int width, int height, int warmupMs, int durationMs, int onscreen,
                        void* nativeWindow, const char* dumpPath) {
    using namespace insgpu;
    try {
        return dup(run_scene(device, width, height, warmupMs, durationMs, onscreen != 0, nativeWindow, dumpPath));
    } catch (const std::exception& e) {
        g_progress = 1000;
        return dup(std::string("{\"ok\":false,\"test\":\"sakura\",\"api\":\"vulkan\",\"error\":\"") + json_escape(e.what()) + "\"}");
    }
}

char* ins_gpu_run_test(int test, int device, int warmupMs, int durationMs) {
    using namespace insgpu;
    if (test < 0 || test >= kTestCount) return dup("{\"ok\":false,\"error\":\"unknown test\"}");
    try {
        if (test == kTestScene) return dup(run_scene(device, 1920, 1080, warmupMs, durationMs, false, nullptr, nullptr));
        return dup(run_synthetic(test, device, warmupMs, durationMs));
    } catch (const std::exception& e) {
        g_progress = 1000;
        return dup(std::string("{\"ok\":false,\"test\":\"") + kGpuTests[test].id + "\",\"api\":\"vulkan\",\"error\":\"" +
                   json_escape(e.what()) + "\"}");
    }
}

const char* ins_gpu_test_id(int test) { return test >= 0 && test < insgpu::kTestCount ? insgpu::kGpuTests[test].id : ""; }
const char* ins_gpu_test_name(int test) { return test >= 0 && test < insgpu::kTestCount ? insgpu::kGpuTests[test].name : ""; }
const char* ins_gpu_test_unit(int test) { return test >= 0 && test < insgpu::kTestCount ? insgpu::kGpuTests[test].unit : ""; }

double ins_gpu_score(int test, double throughput) {
    if (test < 0 || test >= insgpu::kTestCount || !(throughput > 0.0)) return 0.0;
    const double ref = insgpu::kGpuReference[test];
    return ref > 0.0 ? 1000.0 * throughput / ref : 0.0;
}

int ins_gpu_get_progress(void) { return insgpu::g_progress.load(); }
void ins_gpu_cancel(void) { insgpu::g_cancel = true; }

} // extern "C"
