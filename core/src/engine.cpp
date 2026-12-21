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
// Resolves to the vendored zlib 1.3.1 (third_party/zlib, built with Z_PREFIX
// so it can never bind to the system libz).
#include <zlib.h>
#include "aes_accel.h"

#if defined(__linux__)
#include <sys/auxv.h>  // HWCAP: AES instruction detection
#endif
#if defined(__linux__) && !defined(INS_FORCE_PORTABLE_RUNNER)
#define INS_RUNNER_LINUX 1
#include <dirent.h>
#include <sched.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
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
// Process-wide sink that receives each worker's thread-local checksum once at
// the end of a run, so the optimizer can never discard measured work.
std::atomic<uint64_t> g_sink{0};
inline void publish_sink(uint64_t value) { g_sink.fetch_xor(value, std::memory_order_relaxed); }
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
    int section;
};

// TB-9.5 references: Nokia 8 (Snapdragon 835) Multi-Core throughput measured
// with 0.9.3b (hardware AES, bundled zlib). Must match Baseline.kt.
constexpr WorkloadInfo kWorkloads[INS_WORKLOAD_COUNT] = {
    {"Video encoding · x264-inspired", "pixels/s", 227977500.0, INS_SECTION_INTEGER},
    {"Min-cost route planning · MCF-inspired", "solves/s", 17796.0, INS_SECTION_INTEGER},
    {"AES-256 CTR · hardware AES where available", "bytes/s", 10572978750.0, INS_SECTION_CRYPTO},
    {"Ray tracing · POV-Ray-inspired", "pixels/s", 34170000.0, INS_SECTION_FLOAT},
    {"Molecular dynamics · NAMD-inspired", "pair interactions/s", 447506250.0, INS_SECTION_FLOAT},
    {"FP32 lattice fluid simulation · LBM-inspired", "FP32 lattice-cell updates/s", 21294000.0, INS_SECTION_FLOAT},
    {"Tensor-field evolution · BSSN-inspired", "field-cell updates/s", 61306400.0, INS_SECTION_FLOAT},
    {"Finite-element tomography solver · Parest-inspired", "finite-element DOF iterations/s", 45436125.0, INS_SECTION_FLOAT},
    {"Discrete-event network simulation · OMNeT++-inspired", "network events/s", 22678312.0, INS_SECTION_INTEGER},
    {"High-compression data pipeline · XZ-class", "input bytes/s (DEFLATE round-trip)", 147895625.0, INS_SECTION_INTEGER},
};

constexpr double kSectionWeights[INS_SECTION_COUNT] = {0.48, 0.48, 0.04};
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

int ins_workload_section(int w) { return w >= 0 && w < INS_WORKLOAD_COUNT ? kWorkloads[w].section : -1; }
double ins_section_weight(int section) {
    return section >= 0 && section < INS_SECTION_COUNT ? kSectionWeights[section] : 0.0;
}

double ins_aggregate_score(const double* scores) {
    if (!scores) return 0.0;
    double logSum[INS_SECTION_COUNT] = {0.0, 0.0, 0.0};
    int count[INS_SECTION_COUNT] = {0, 0, 0};
    for (int w = 0; w < INS_WORKLOAD_COUNT; ++w) {
        if (!(scores[w] > 0.0) || !std::isfinite(scores[w])) return 0.0;
        logSum[kWorkloads[w].section] += std::log(scores[w]);
        ++count[kWorkloads[w].section];
    }
    double total = 0.0;
    for (int s = 0; s < INS_SECTION_COUNT; ++s) total += kSectionWeights[s] * logSum[s] / count[s];
    return std::exp(total);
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

char* ins_run_memory_workload(int kernel, int threads, int durationMs, int targetCpu, long long arrayBytes,
                              int perThreadArrays) {
    return dup_json(impl_runMemoryWorkload(kernel, threads, durationMs, targetCpu, arrayBytes, perThreadArrays != 0));
}
char* ins_result_proof(const char* seed) {
    // Iterations per workload: about 0.1-0.3 s each on a phone big core.
    constexpr uint64_t kIterations[INS_WORKLOAD_COUNT] = {4, 400, 2000, 8, 8, 4, 4, 4, 400, 4};
    const std::string text = seed ? seed : "";
    const auto start = Clock::now();
    std::ostringstream json;
    json << "{\"proofVersion\":" << INS_PROOF_VERSION << ",\"seed\":\"";
    for (char c : text)
        if (c != '"' && c != '\\' && static_cast<unsigned char>(c) >= 0x20) json << c;
    json << "\",\"workloads\":[";
    for (int w = 0; w < INS_WORKLOAD_COUNT; ++w) {
        // FNV-1a 64 of "<seed>:<workload>" gives the dataset seed.
        uint64_t h = 1469598103934665603ULL;
        const std::string key = text + ":" + std::to_string(w);
        for (unsigned char c : key) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        CpuSuiteWorkload workload(w, h);
        workload.setIterationBudget(kIterations[w]);
        const uint64_t units = workload.runUntil(Clock::time_point::max());
        const uint64_t digest = workload.sink() ^ (units * 0x9E3779B97F4A7C15ULL);
        char hex[17];
        std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(digest));
        json << (w ? "," : "") << "{\"id\":" << w << ",\"iterations\":" << kIterations[w] << ",\"units\":" << units
             << ",\"digest\":\"" << hex << "\"}";
    }
    json << "],\"ms\":" << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count() << "}";
    return dup_json(json.str());
}

char* ins_run_latency_point(int targetCpu, long long bytes) {
    return dup_json(impl_runLatencyPoint(targetCpu, bytes));
}

void ins_free(char* json) { std::free(json); }

} // extern "C"
