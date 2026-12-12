// Insomniac benchmark engine. One translation unit: the shared workloads plus
// exactly one platform runner, exposed through the C API in insomniac.h.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "insomniac/insomniac.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <zlib.h>

#if defined(__linux__) && !defined(INS_FORCE_PORTABLE_RUNNER)
#define INS_RUNNER_LINUX 1
#include <dirent.h>
#include <sched.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#ifndef INS_ENGINE_VERSION
#define INS_ENGINE_VERSION "dev"
#endif

namespace {
using Clock = std::chrono::steady_clock;
constexpr int kCpuSuiteWorkloadCount = INS_WORKLOAD_COUNT;
std::atomic<uint64_t> g_sink{0};
std::atomic<bool> g_cancelSingleCoreSuite{false};
// Suite progress is expressed in permille-workload units: 0..10000 for ten lanes.
std::atomic<int> g_singleCoreSuiteProgressPermille{0};

#include "workloads.inc"
} // namespace

#if INS_RUNNER_LINUX
#include "runner_linux.inc"
#else
#include "runner_portable.inc"
#endif

namespace {
char* dup_json(const std::string& value) {
    char* out = static_cast<char*>(std::malloc(value.size() + 1));
    if (out) std::memcpy(out, value.c_str(), value.size() + 1);
    return out;
}

struct WorkloadInfo {
    const char* name;
    const char* unit;
    double reference;
};

// Reference throughputs: Nokia 8 (Snapdragon 835) three-run multi-core aggregate.
constexpr WorkloadInfo kWorkloads[INS_WORKLOAD_COUNT] = {
    {"Video encoding · x264-inspired", "pixels/s", 2.26e8},
    {"Min-cost route planning · MCF-inspired", "solves/s", 15731.0},
    {"AES-256 CTR · software", "bytes/s", 1.67e8},
    {"Ray tracing · POV-Ray-inspired", "pixels/s", 3.4e7},
    {"Molecular dynamics · NAMD-inspired", "pair interactions/s", 4.35e8},
    {"FP32 lattice fluid simulation · LBM-inspired", "FP32 lattice-cell updates/s", 2.08e7},
    {"Tensor-field evolution · BSSN-inspired", "field-cell updates/s", 6.304e7},
    {"Finite-element tomography solver · Parest-inspired", "finite-element DOF iterations/s", 4.555e7},
    {"Discrete-event network simulation · OMNeT++-inspired", "network events/s", 1.335e7},
    {"High-compression data pipeline · XZ-class", "input bytes/s (DEFLATE round-trip)", 1.4255e8},
};
} // namespace

extern "C" {

const char* ins_engine_version(void) { return INS_ENGINE_VERSION; }

const char* ins_platform(void) {
#if defined(__ANDROID__)
    return "android";
#elif defined(__linux__)
    return "linux";
#elif defined(_WIN32)
    return "windows";
#elif defined(__APPLE__) && TARGET_OS_IPHONE
    return "ios";
#elif defined(__APPLE__)
    return "macos";
#else
    return "unknown";
#endif
}

int ins_affinity_supported(void) {
#if INS_RUNNER_LINUX
    return 1;
#else
    return plat_affinity_supported() ? 1 : 0;
#endif
}

const char* ins_workload_name(int w) { return w >= 0 && w < INS_WORKLOAD_COUNT ? kWorkloads[w].name : ""; }
const char* ins_workload_unit(int w) { return w >= 0 && w < INS_WORKLOAD_COUNT ? kWorkloads[w].unit : ""; }
double ins_reference_throughput(int w) { return w >= 0 && w < INS_WORKLOAD_COUNT ? kWorkloads[w].reference : 0.0; }

double ins_score(int w, double throughput) {
    const double reference = ins_reference_throughput(w);
    if (!(throughput > 0.0) || !std::isfinite(throughput) || reference <= 0.0) return 0.0;
    return throughput / reference * INS_REFERENCE_POINTS;
}

char* ins_get_cpu_info(void) { return dup_json(impl_getCpuInfo()); }
char* ins_get_memory_info(void) { return dup_json(impl_getMemoryInfo()); }

char* ins_run_workload(int workload, int threads, int warmupMs, int durationMs, int targetCpu) {
    return dup_json(impl_runWorkload(workload, threads, warmupMs, durationMs, targetCpu));
}

void ins_begin_single_core_suite(void) {
    g_cancelSingleCoreSuite.store(false, std::memory_order_release);
    g_singleCoreSuiteProgressPermille.store(0, std::memory_order_release);
}
int ins_get_single_core_suite_progress(void) {
    return g_singleCoreSuiteProgressPermille.load(std::memory_order_acquire);
}
void ins_cancel_single_core_suite(void) {
    g_cancelSingleCoreSuite.store(true, std::memory_order_release);
}
char* ins_run_single_core_suite(int targetCpu, int warmupMs, int durationMs, int interTestCooldownMs) {
    return dup_json(impl_runSingleCoreSuite(targetCpu, warmupMs, durationMs, interTestCooldownMs));
}

char* ins_profile_core(int cpu, int warmupMs, int sampleMs, int repetitions) {
    return dup_json(impl_profileCore(cpu, warmupMs, sampleMs, repetitions));
}
char* ins_profile_all_possible_cores(int warmupMs, int sampleMs, int repetitions, int activationMs) {
    return dup_json(impl_profileAllPossibleCores(warmupMs, sampleMs, repetitions, activationMs));
}

char* ins_run_memory_workload(int kernel, int threads, int durationMs, int targetCpu, long long arrayBytes) {
    return dup_json(impl_runMemoryWorkload(kernel, threads, durationMs, targetCpu, arrayBytes));
}

void ins_free(char* json) { std::free(json); }

} // extern "C"
