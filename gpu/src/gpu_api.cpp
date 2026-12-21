// C API of the GPU benchmark: dispatches to the selected backend (Vulkan or
// OpenGL / OpenGL ES) and turns exceptions into error results.
#include "insomniac/insomniac_gpu.h"
#include "gpu_backends.hpp"
#include "sakura_geometry.hpp"
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

namespace insgpu {

std::atomic<int> g_progress{0};
std::atomic<bool> g_cancel{false};

namespace {

#include "gpu_shared.hpp"
static_assert(kTestCount == INS_GPU_TEST_COUNT, "insomniac_gpu.h and gpu_shared.hpp disagree on the test count");

std::atomic<int> g_api{INS_GPU_API_VULKAN};

const char* api_id(int api) {
    return api == INS_GPU_API_OPENGL ? "opengl" : api == INS_GPU_API_GL3 ? "opengl3" : "vulkan";
}

char* dup(const std::string& s) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (out) std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

template <class F>
char* guarded(const char* test, F&& run) {
    try {
        return dup(run());
    } catch (const std::exception& e) {
        g_progress = 1000;
        return dup(std::string("{\"ok\":false,") + (test ? std::string("\"test\":\"") + test + "\"," : std::string()) +
                   "\"api\":\"" + api_id(g_api) + "\",\"devices\":[],\"error\":\"" + json_escape(e.what()) + "\"}");
    }
}

} // namespace
} // namespace insgpu

extern "C" {

void ins_gpu_set_api(int api) {
    insgpu::g_api = (api == INS_GPU_API_OPENGL || api == INS_GPU_API_GL3) ? api : INS_GPU_API_VULKAN;
}
int ins_gpu_get_api(void) { return insgpu::g_api.load(); }
const char* ins_gpu_api_name(int api) {
#if defined(__ANDROID__)
    return api == INS_GPU_API_OPENGL ? "OpenGL ES" : api == INS_GPU_API_GL3 ? "OpenGL ES 3.0" : "Vulkan";
#else
    return api == INS_GPU_API_OPENGL ? "OpenGL" : api == INS_GPU_API_GL3 ? "OpenGL 3.3" : "Vulkan";
#endif
}
const char* ins_gpu_score_version(void) {
    return insgpu::g_api == INS_GPU_API_GL3 ? INS_GPU_SCORE_VERSION "-GL3" : INS_GPU_SCORE_VERSION;
}

char* ins_gpu_get_info(void) {
    using namespace insgpu;
    return guarded(nullptr, [] {
        return g_api == INS_GPU_API_VULKAN ? vk_get_info() : gl_get_info(g_api == INS_GPU_API_GL3);
    });
}

char* ins_gpu_run_scene(int device, int width, int height, int warmupMs, int durationMs, int onscreen,
                        void* nativeWindow, const char* dumpPath) {
    using namespace insgpu;
    return guarded("sakura", [&] {
        return g_api == INS_GPU_API_VULKAN
            ? vk_run_scene(device, width, height, warmupMs, durationMs, onscreen != 0, nativeWindow, dumpPath)
            : gl_run_scene(device, width, height, warmupMs, durationMs, onscreen != 0, nativeWindow, dumpPath,
                           g_api == INS_GPU_API_GL3);
    });
}

char* ins_gpu_run_test(int test, int device, int warmupMs, int durationMs) {
    using namespace insgpu;
    if (test < 0 || test >= INS_GPU_TEST_COUNT) return dup("{\"ok\":false,\"error\":\"unknown test\"}");
    return guarded(kGpuTests[test].id, [&] {
        const bool gl = g_api != INS_GPU_API_VULKAN, reduced = g_api == INS_GPU_API_GL3;
        if (test == INS_GPU_TEST_COUNT - 1)
            return gl ? gl_run_scene(device, 1920, 1080, warmupMs, durationMs, false, nullptr, nullptr, reduced)
                      : vk_run_scene(device, 1920, 1080, warmupMs, durationMs, false, nullptr, nullptr);
        return gl ? gl_run_synthetic(test, device, warmupMs, durationMs, reduced)
                  : vk_run_synthetic(test, device, warmupMs, durationMs);
    });
}

const char* ins_gpu_test_id(int test) { return test >= 0 && test < INS_GPU_TEST_COUNT ? insgpu::kGpuTests[test].id : ""; }
const char* ins_gpu_test_name(int test) { return test >= 0 && test < INS_GPU_TEST_COUNT ? insgpu::kGpuTests[test].name : ""; }
const char* ins_gpu_test_unit(int test) { return test >= 0 && test < INS_GPU_TEST_COUNT ? insgpu::kGpuTests[test].unit : ""; }

double ins_gpu_score(int test, double throughput) {
    if (test < 0 || test >= INS_GPU_TEST_COUNT || !(throughput > 0.0)) return 0.0;
    return 1000.0 * throughput / insgpu::kGpuReference[test];
}

int ins_gpu_get_progress(void) { return insgpu::g_progress.load(); }
void ins_gpu_cancel(void) { insgpu::g_cancel = true; }

} // extern "C"
