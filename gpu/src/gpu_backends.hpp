// The two GPU backends behind the C API in insomniac_gpu.h. Each returns the
// result JSON or throws; gpu_api.cpp turns exceptions into error results.
#pragma once
#include <atomic>
#include <cstddef>
#include <string>

extern "C" const unsigned char ins_sakura_pack[];
extern "C" const size_t ins_sakura_pack_size;

namespace insgpu {

// Progress of the running test (0..1000) and the cancel request, shared by both backends.
extern std::atomic<int> g_progress;
extern std::atomic<bool> g_cancel;

std::string vk_get_info();
std::string vk_run_scene(int device, int width, int height, int warmupMs, int durationMs, bool onscreen,
                         void* nativeWindow, const char* dumpPath);
std::string vk_run_synthetic(int test, int device, int warmupMs, int durationMs);

// reduced: OpenGL ES 3.0 / OpenGL 3.3 (no compute: five tests, scene post-processing as fragment passes).
std::string gl_get_info(bool reduced);
std::string gl_run_scene(int device, int width, int height, int warmupMs, int durationMs, bool onscreen,
                         void* nativeWindow, const char* dumpPath, bool reduced);
std::string gl_run_synthetic(int test, int device, int warmupMs, int durationMs, bool reduced);

} // namespace insgpu
