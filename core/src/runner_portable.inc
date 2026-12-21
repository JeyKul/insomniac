// Portable runner for Windows, macOS and iOS. Runs the same workloads with the
// same timing rules, seeds and throughput math as runner_linux.inc; only CPU
// placement differs:
//   Windows       hard affinity via SetThreadGroupAffinity, power throttling off
//   macOS / iOS   no affinity API; benchmark threads use QOS_CLASS_USER_INTERACTIVE
//                 so the scheduler keeps them on performance cores
// Included once into engine.cpp after workloads.inc.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <malloc.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#endif

namespace {

struct LogicalCpu {
    int id = 0;               // dense index used by the API
    int group = 0;            // Windows processor group
    int number = 0;           // processor number within the group
    int coreId = 0;           // physical core index
    int efficiencyClass = 0;  // higher = faster core (Windows); Apple: perf level, 0 = P
};

// ---------------- platform layer ----------------
#if defined(_WIN32)

std::vector<LogicalCpu> plat_cpus() {
    std::vector<LogicalCpu> cpus;
    DWORD length = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &length);
    std::vector<char> buffer(length);
    auto* info = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data());
    if (length == 0 || !GetLogicalProcessorInformationEx(RelationProcessorCore, info, &length)) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        for (DWORD i = 0; i < si.dwNumberOfProcessors && i < 64; ++i) {
            LogicalCpu cpu;
            cpu.id = static_cast<int>(i);
            cpu.number = static_cast<int>(i);
            cpu.coreId = static_cast<int>(i);
            cpus.push_back(cpu);
        }
        return cpus;
    }
    int coreIndex = 0;
    for (DWORD offset = 0; offset < length;) {
        auto* entry = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
        if (entry->Relationship == RelationProcessorCore) {
            for (WORD g = 0; g < entry->Processor.GroupCount; ++g) {
                const GROUP_AFFINITY& ga = entry->Processor.GroupMask[g];
                for (int bit = 0; bit < 64; ++bit) {
                    if (!(ga.Mask & (static_cast<KAFFINITY>(1) << bit))) continue;
                    LogicalCpu cpu;
                    cpu.group = ga.Group;
                    cpu.number = bit;
                    cpu.coreId = coreIndex;
                    cpu.efficiencyClass = entry->Processor.EfficiencyClass;
                    cpus.push_back(cpu);
                }
            }
            ++coreIndex;
        }
        offset += entry->Size;
    }
    std::sort(cpus.begin(), cpus.end(), [](const LogicalCpu& a, const LogicalCpu& b) {
        return a.group != b.group ? a.group < b.group : a.number < b.number;
    });
    for (size_t i = 0; i < cpus.size(); ++i) cpus[i].id = static_cast<int>(i);
    return cpus;
}

bool plat_affinity_supported() { return true; }

bool plat_pin(const LogicalCpu& cpu) {
    GROUP_AFFINITY ga{};
    ga.Group = static_cast<WORD>(cpu.group);
    ga.Mask = static_cast<KAFFINITY>(1) << cpu.number;
    if (!SetThreadGroupAffinity(GetCurrentThread(), &ga, nullptr)) return false;
    // Affinity takes effect at the next dispatch; yield until we are there.
    for (int i = 0; i < 100; ++i) {
        PROCESSOR_NUMBER pn;
        GetCurrentProcessorNumberEx(&pn);
        if (pn.Group == cpu.group && pn.Number == cpu.number) return true;
        SwitchToThread();
        Sleep(1);
    }
    return false;
}

int plat_current_cpu(const std::vector<LogicalCpu>& cpus) {
    PROCESSOR_NUMBER pn;
    GetCurrentProcessorNumberEx(&pn);
    for (const auto& cpu : cpus)
        if (cpu.group == pn.Group && cpu.number == pn.Number) return cpu.id;
    return -1;
}

// Foreground-equivalent scheduling: opt out of EcoQoS so Windows does not park
// benchmark threads on efficiency cores or clock them down. SetThreadInformation
// is Windows 8+, so resolve it at runtime to keep the exe loadable on Windows 7.
void plat_prepare_benchmark_thread() {
    struct PowerThrottlingState {
        ULONG Version;
        ULONG ControlMask;
        ULONG StateMask;
    };
    using SetThreadInformationFn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    static const auto setThreadInformation = reinterpret_cast<SetThreadInformationFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadInformation")));
    if (!setThreadInformation) return;
    constexpr int kThreadPowerThrottling = 3;          // THREAD_INFORMATION_CLASS
    PowerThrottlingState state{1, 0x1, 0};             // version 1, EXECUTION_SPEED, off
    setThreadInformation(GetCurrentThread(), kThreadPowerThrottling, &state, sizeof(state));
}

uint64_t plat_total_ram() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return GlobalMemoryStatusEx(&status) ? status.ullTotalPhys : 0;
}

uint64_t plat_largest_cache() {
    DWORD length = 0;
    GetLogicalProcessorInformationEx(RelationCache, nullptr, &length);
    if (length == 0) return 0;
    std::vector<char> buffer(length);
    auto* info = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data());
    if (!GetLogicalProcessorInformationEx(RelationCache, info, &length)) return 0;
    uint64_t largest = 0;
    for (DWORD offset = 0; offset < length;) {
        auto* entry = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
        if (entry->Relationship == RelationCache && entry->Cache.Level >= 2 &&
            (entry->Cache.Type == CacheUnified || entry->Cache.Type == CacheData))
            largest = std::max<uint64_t>(largest, entry->Cache.CacheSize);
        offset += entry->Size;
    }
    return largest;
}

void* plat_aligned_alloc(size_t bytes) { return _aligned_malloc(bytes, 4096); }
void plat_aligned_free(void* p) { _aligned_free(p); }

#else  // Apple and other POSIX systems without a hard-affinity API

#if defined(__APPLE__)
template <typename T>
bool sysctl_value(const char* name, T& out) {
    size_t size = sizeof(out);
    return sysctlbyname(name, &out, &size, nullptr, 0) == 0;
}
#endif

std::vector<LogicalCpu> plat_cpus() {
    std::vector<LogicalCpu> cpus;
#if defined(__APPLE__)
    // perflevel0 = performance cores, perflevel1 = efficiency cores.
    int levels = 0;
    if (sysctl_value("hw.nperflevels", levels) && levels > 0) {
        int core = 0;
        for (int level = 0; level < levels; ++level) {
            char name[64];
            int logical = 0, physical = 0;
            std::snprintf(name, sizeof(name), "hw.perflevel%d.logicalcpu", level);
            if (!sysctl_value(name, logical)) continue;
            std::snprintf(name, sizeof(name), "hw.perflevel%d.physicalcpu", level);
            if (!sysctl_value(name, physical) || physical <= 0) physical = logical;
            const int perCore = std::max(1, logical / std::max(1, physical));
            for (int i = 0; i < logical; ++i) {
                LogicalCpu cpu;
                cpu.id = static_cast<int>(cpus.size());
                cpu.coreId = core + i / perCore;
                cpu.efficiencyClass = level;
                cpus.push_back(cpu);
            }
            core += physical;
        }
    }
    if (cpus.empty()) {
        int logical = 0;
        if (!sysctl_value("hw.logicalcpu", logical) || logical <= 0)
            logical = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
        for (int i = 0; i < logical; ++i) {
            LogicalCpu cpu;
            cpu.id = i;
            cpu.coreId = i;
            cpus.push_back(cpu);
        }
    }
#else
    const int logical = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    for (int i = 0; i < logical; ++i) {
        LogicalCpu cpu;
        cpu.id = i;
        cpu.coreId = i;
        cpus.push_back(cpu);
    }
#endif
    return cpus;
}

bool plat_affinity_supported() { return false; }
bool plat_pin(const LogicalCpu&) { return false; }
int plat_current_cpu(const std::vector<LogicalCpu>&) { return -1; }

void plat_prepare_benchmark_thread() {
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
}

uint64_t plat_total_ram() {
#if defined(__APPLE__)
    uint64_t bytes = 0;
    return sysctl_value("hw.memsize", bytes) ? bytes : 0;
#else
    return 0;
#endif
}

uint64_t plat_largest_cache() {
#if defined(__APPLE__)
    uint64_t largest = 0;
    for (const char* name : {"hw.perflevel0.l2cachesize", "hw.l2cachesize", "hw.l3cachesize"}) {
        uint64_t value = 0;
        if (sysctl_value(name, value)) largest = std::max(largest, value);
    }
    return largest;
#else
    return 0;
#endif
}

void* plat_aligned_alloc(size_t bytes) {
    void* p = nullptr;
    return posix_memalign(&p, 4096, bytes) == 0 ? p : nullptr;
}
void plat_aligned_free(void* p) { std::free(p); }

#endif

// ---------------- shared runner logic ----------------

constexpr int kPlacementSliceMs = 20;

const std::vector<LogicalCpu>& cpu_list() {
    static const std::vector<LogicalCpu> cpus = plat_cpus();
    return cpus;
}

const LogicalCpu* find_cpu(int id) {
    for (const auto& cpu : cpu_list())
        if (cpu.id == id) return &cpu;
    return nullptr;
}

const char* placement_mode() {
    return plat_affinity_supported() ? "pinned" : "scheduler_qos";
}

bool on_cpu(int id) { return plat_current_cpu(cpu_list()) == id; }

std::string cpu_list_json(int cpu) { return cpu >= 0 ? "[" + std::to_string(cpu) + "]" : "[]"; }

// Same rule as the Linux runner: a slice whose placement changed is not
// counted, the thread is re-pinned, re-warmed briefly, and measurement
// continues until the full verified duration is collected. Without hard
// affinity every slice counts.
struct PortableLane {
    bool ok = false;
    bool cancelled = false;
    const char* error = "";
    uint64_t units = 0;
    double validSeconds = 0.0;
    int cpuStart = -1;
    int cpuEnd = -1;
    int repins = 0;
    int discardedSlices = 0;
    int aesImplementation = -1;
};

using PortableProgressFn = std::function<void(double)>;

bool portable_verified_phase(CpuSuiteWorkload& workload, int cpu, int durationMs, bool measure,
                             PortableLane& lane, const std::atomic<bool>* cancel,
                             const PortableProgressFn& progress) {
    const bool pinned = cpu >= 0 && plat_affinity_supported();
    const LogicalCpu* target = pinned ? find_cpu(cpu) : nullptr;
    const double goal = static_cast<double>(std::max(0, durationMs)) / 1000.0;
    const auto hardDeadline = Clock::now() + std::chrono::milliseconds(static_cast<int64_t>(durationMs) * 3 + 1000);
    double valid = 0.0;
    uint64_t units = 0;
    bool first = true;
    while (valid < goal) {
        if (cancel && cancel->load(std::memory_order_acquire)) {
            lane.cancelled = true;
            lane.error = "cancelled";
            return false;
        }
        if (Clock::now() > hardDeadline) {
            lane.error = "placement_unstable";
            return false;
        }
        if (pinned && !on_cpu(cpu)) {
            ++lane.repins;
            if (!target || !plat_pin(*target)) {
                lane.error = "exclusive_affinity_not_obtained";
                return false;
            }
            (void)workload.runUntil(Clock::now() + std::chrono::milliseconds(250));
            continue;
        }
        if (first && measure) lane.cpuStart = plat_current_cpu(cpu_list());
        first = false;
        const auto sliceStart = Clock::now();
        const auto remaining = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(goal - valid));
        const uint64_t done = workload.runUntil(
            sliceStart + std::min<Clock::duration>(std::chrono::milliseconds(kPlacementSliceMs), remaining));
        const auto finished = Clock::now();
        if (!pinned || on_cpu(cpu)) {
            valid += std::chrono::duration<double>(finished - sliceStart).count();
            units += done;
        } else {
            ++lane.discardedSlices;
        }
        if (progress && goal > 0.0) progress(std::min(1.0, valid / goal));
    }
    if (measure) {
        lane.units = units;
        lane.validSeconds = valid;
        lane.cpuEnd = plat_current_cpu(cpu_list());
    }
    return true;
}

PortableLane portable_single_core_lane(int workloadId, int cpu, int warmupMs, int durationMs,
                                       const std::atomic<bool>* cancel,
                                       const PortableProgressFn& warmupProgress,
                                       const PortableProgressFn& measureProgress) {
    PortableLane lane;
    CpuSuiteWorkload prepared(workloadId, suite_lane_seed(workloadId));
    if (workloadId == 2) lane.aesImplementation = prepared.aesImplementation();
    bool ok = warmupMs <= 0 || portable_verified_phase(prepared, cpu, warmupMs, false, lane, cancel, warmupProgress);
    if (ok) ok = portable_verified_phase(prepared, cpu, durationMs, true, lane, cancel, measureProgress);
    publish_sink(prepared.sink());
    lane.ok = ok && lane.units > 0 && lane.validSeconds > 0.0;
    if (ok && !lane.ok) lane.error = "no_work_completed";
    return lane;
}

void append_portable_lane(std::ostringstream& json, const PortableLane& lane, bool wantPin) {
    json << std::fixed << std::setprecision(6)
         << ",\"ok\":" << (lane.ok ? "true" : "false")
         << ",\"throughput\":" << (lane.validSeconds > 0.0 ? static_cast<double>(lane.units) / lane.validSeconds : 0.0)
         << ",\"affinityApplied\":" << (lane.ok && wantPin ? "true" : "false")
         << ",\"placement\":\"" << placement_mode() << "\""
         << ",\"threadsUsed\":1"
         << ",\"executionCpu\":" << lane.cpuStart
         << ",\"executionCpus\":" << cpu_list_json(lane.cpuStart)
         << ",\"executionCpusEnd\":" << cpu_list_json(lane.cpuEnd)
         << ",\"repins\":" << lane.repins
         << ",\"discardedSlices\":" << lane.discardedSlices
         << ",\"tolerantPlacement\":true";
    if (lane.aesImplementation >= 0)
        json << ",\"aesImplementation\":\"" << aes_implementation_name(lane.aesImplementation) << "\"";
    json << ",\"elapsedSeconds\":" << lane.validSeconds
         << ",\"error\":\"" << lane.error << "\"";
}

std::string run_multi_core(int workload, int warmupMs, int durationMs) {
    const auto& cpus = cpu_list();
    const int threads = static_cast<int>(cpus.size());
    std::atomic<uint64_t> total{0};
    std::atomic<int> ready{0};
    std::atomic<int> warmupReady{0};
    std::atomic<int> placementEvents{0};
    std::atomic<int> aesImplementation{-1};
    std::atomic<bool> beginWarmup{false};
    std::atomic<bool> beginMeasure{false};
    std::vector<char> pinned(static_cast<size_t>(threads), 0);
    std::vector<int> observedCpus(static_cast<size_t>(threads), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(threads), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(threads));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(threads));
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(threads));
    Clock::time_point warmupEnd;
    Clock::time_point end;
    const int warmup = clamp_warmup_ms(warmupMs);
    const int duration = clamp_duration_ms(durationMs);
    const bool hard = plat_affinity_supported();

    // A worker the OS moved is re-pinned at the next slice; its work still
    // counts, because multi-core throughput is the total work the machine
    // delivered in the measured window (same rule as the Linux runner).
    auto runPlaced = [&](CpuSuiteWorkload& prepared, const LogicalCpu& cpu, Clock::time_point until) -> uint64_t {
        uint64_t done = 0;
        while (Clock::now() < until) {
            done += prepared.runUntil(std::min(until, Clock::now() + std::chrono::milliseconds(kPlacementSliceMs)));
            if (hard && !on_cpu(cpu.id)) {
                placementEvents.fetch_add(1, std::memory_order_relaxed);
                (void)plat_pin(cpu);
            }
        }
        return done;
    };

    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&, t]() {
            const size_t slot = static_cast<size_t>(t);
            plat_prepare_benchmark_thread();
            pinned[slot] = (!hard || plat_pin(cpus[slot])) ? 1 : 0;
            CpuSuiteWorkload prepared(workload, multi_core_seed(t));
            if (workload == 2) aesImplementation.store(prepared.aesImplementation(), std::memory_order_relaxed);
            ready.fetch_add(1, std::memory_order_release);
            while (!beginWarmup.load(std::memory_order_acquire)) std::this_thread::yield();
            if (!pinned[slot]) {
                publish_sink(prepared.sink());
                return;
            }
            (void)runPlaced(prepared, cpus[slot], warmupEnd);
            warmupReady.fetch_add(1, std::memory_order_release);
            while (!beginMeasure.load(std::memory_order_acquire)) std::this_thread::yield();
            observedCpus[slot] = plat_current_cpu(cpus);
            workerStarts[slot] = Clock::now();
            total.fetch_add(runPlaced(prepared, cpus[slot], end), std::memory_order_relaxed);
            workerEnds[slot] = Clock::now();
            observedCpusEnd[slot] = plat_current_cpu(cpus);
            publish_sink(prepared.sink());
        });
    }
    while (ready.load(std::memory_order_acquire) < threads) std::this_thread::yield();
    std::vector<int> used, unavailable;
    for (int t = 0; t < threads; ++t) {
        if (pinned[static_cast<size_t>(t)]) used.push_back(t);
        else unavailable.push_back(cpus[static_cast<size_t>(t)].id);
    }
    const int usedCount = static_cast<int>(used.size());
    warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
    beginWarmup.store(true, std::memory_order_release);
    while (warmupReady.load(std::memory_order_acquire) < usedCount) std::this_thread::yield();
    end = Clock::now() + std::chrono::milliseconds(duration);
    beginMeasure.store(true, std::memory_order_release);
    for (auto& worker : pool) worker.join();

    if (usedCount == 0)
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":0,"
               "\"executionCpu\":-1,\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],"
               "\"error\":\"no_cpu_could_be_pinned\"}";

    std::vector<int> targets, requested, startCpus, endCpus;
    for (const auto& cpu : cpus) requested.push_back(cpu.id);
    auto firstStart = workerStarts[static_cast<size_t>(used.front())];
    auto lastEnd = workerEnds[static_cast<size_t>(used.front())];
    for (int t : used) {
        const size_t slot = static_cast<size_t>(t);
        targets.push_back(cpus[slot].id);
        startCpus.push_back(observedCpus[slot]);
        endCpus.push_back(observedCpusEnd[slot]);
        firstStart = std::min(firstStart, workerStarts[slot]);
        lastEnd = std::max(lastEnd, workerEnds[slot]);
    }
    const double seconds = std::chrono::duration<double>(lastEnd - firstStart).count();
    const double throughput = seconds <= 0.0 ? 0.0 : static_cast<double>(total.load()) / seconds;

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << (total.load() > 0 ? "true" : "false")
         << ",\"throughput\":" << throughput
         << ",\"affinityApplied\":" << (hard ? "true" : "false")
         << ",\"tolerantPlacement\":true"
         << ",\"placement\":\"" << placement_mode() << "\""
         << ",\"threadsUsed\":" << usedCount
         << ",\"coresExpected\":" << threads
         << ",\"partial\":" << (usedCount < threads ? "true" : "false")
         << ",\"placementEvents\":" << placementEvents.load()
         << ",\"cpuListSource\":\"" << ins_platform() << "\""
         << ",\"warmupMs\":" << warmup
         << ",\"measuredDurationMs\":" << duration
         << ",\"executionCpu\":" << startCpus.front()
         << ",\"targetCpus\":";
    append_list(json, targets);
    json << ",\"requestedCpus\":";
    append_list(json, requested);
    json << ",\"unavailableCpus\":";
    append_list(json, unavailable);
    json << ",\"restrictedCpus\":[],\"executionCpus\":";
    append_list(json, startCpus);
    json << ",\"executionCpusEnd\":";
    append_list(json, endCpus);
    if (workload == 2 && aesImplementation.load() >= 0)
        json << ",\"aesImplementation\":\"" << aes_implementation_name(aesImplementation.load()) << "\"";
    json << ",\"elapsedSeconds\":" << seconds << "}";
    return json.str();
}

// Run `body` on a fresh thread prepared like a benchmark worker, optionally
// pinned to `targetCpu`, so the caller's thread never inherits affinity/QoS.
template <typename Body>
void on_benchmark_thread(int targetCpu, bool& pinned, Body&& body) {
    std::thread worker([&]() {
        plat_prepare_benchmark_thread();
        const LogicalCpu* cpu = targetCpu >= 0 ? find_cpu(targetCpu) : nullptr;
        pinned = cpu && plat_affinity_supported() && plat_pin(*cpu);
        body();
    });
    worker.join();
}

bool single_target_invalid(int targetCpu) {
    return targetCpu >= 0 && plat_affinity_supported() && !find_cpu(targetCpu);
}

std::string run_single_core(int workload, int targetCpu, int warmupMs, int durationMs) {
    const int warmup = clamp_warmup_ms(warmupMs);
    const int duration = clamp_duration_ms(durationMs);
    const bool wantPin = plat_affinity_supported() && targetCpu >= 0;
    bool pinned = false;
    PortableLane lane;
    on_benchmark_thread(targetCpu, pinned, [&]() {
        if (wantPin && !pinned) {
            lane.error = "exclusive_affinity_not_obtained";
            return;
        }
        lane = portable_single_core_lane(workload, wantPin ? targetCpu : -1, warmup, duration,
                                         nullptr, nullptr, nullptr);
    });
    std::ostringstream json;
    json << "{\"targetCpus\":" << cpu_list_json(targetCpu)
         << ",\"warmupMs\":" << warmup
         << ",\"measuredDurationMs\":" << duration;
    append_portable_lane(json, lane, wantPin);
    json << "}";
    return json.str();
}

} // namespace

static std::string impl_getCpuInfo() {
    std::ostringstream json;
    json << "{\"cpus\":[";
    const auto& cpus = cpu_list();
    for (size_t i = 0; i < cpus.size(); ++i) {
        const auto& cpu = cpus[i];
        if (i) json << ",";
        json << "{\"id\":" << cpu.id
             << ",\"present\":true,\"presenceKnown\":true,\"possible\":true,\"possibleFallback\":false"
             << ",\"online\":true,\"onlineKnown\":true,\"allowed\":true"
             << ",\"capacity\":-1,\"clusterId\":" << cpu.efficiencyClass
             << ",\"coreId\":" << cpu.coreId
             << ",\"efficiencyClass\":" << cpu.efficiencyClass << "}";
    }
    json << "],\"affinityKnown\":" << (plat_affinity_supported() ? "true" : "false")
         << ",\"affinitySupported\":" << (plat_affinity_supported() ? "true" : "false")
         << ",\"placement\":\"" << placement_mode() << "\""
         << ",\"onlineListKnown\":true,\"inventoryComplete\":true"
         << ",\"platform\":\"" << ins_platform() << "\"}";
    return json.str();
}

static std::string impl_getMemoryInfo() {
    const uint64_t totalRam = plat_total_ram();
    const uint64_t largestCache = plat_largest_cache();
    char result[256];
    std::snprintf(result, sizeof(result),
                  "{\"totalRamBytes\":%llu,\"largestCpuCacheBytes\":%llu,\"recommendedArrayBytes\":%llu}",
                  static_cast<unsigned long long>(totalRam),
                  static_cast<unsigned long long>(largestCache),
                  static_cast<unsigned long long>(compute_recommended_stream_bytes(totalRam, largestCache)));
    return result;
}

static std::string impl_runWorkload(int workload, int, int warmupMs, int durationMs, int targetCpu) {
    if (workload < 0 || workload >= kCpuSuiteWorkloadCount)
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"error\":\"invalid_workload_id\"}";
    if (targetCpu < 0) return run_multi_core(workload, warmupMs, durationMs);
    if (single_target_invalid(targetCpu))
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":1,"
               "\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],\"error\":\"selected_cpu_not_possible\"}";
    return run_single_core(workload, targetCpu, warmupMs, durationMs);
}

static std::string impl_runSingleCoreSuite(int targetCpu, int warmupMs, int durationMs, int interTestCooldownMs) {
    g_singleCoreSuiteProgressPermille.store(0, std::memory_order_release);
    if (single_target_invalid(targetCpu))
        return "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"selected_cpu_not_possible\"}";
    const int warmup = clamp_warmup_ms(warmupMs);
    const int duration = clamp_suite_duration_ms(durationMs);
    const int cooldown = clamp_cooldown_ms(interTestCooldownMs);
    const bool wantPin = plat_affinity_supported() && targetCpu >= 0;
    bool pinned = false;
    std::ostringstream json;
    bool allOk = true;
    bool cancelled = false;

    on_benchmark_thread(targetCpu, pinned, [&]() {
        json << "{\"targetCpu\":" << targetCpu
             << ",\"threadsUsed\":1"
             << ",\"placement\":\"" << placement_mode() << "\""
             << ",\"cpuListSource\":\"" << ins_platform() << "\""
             << ",\"tolerantPlacement\":true"
             << ",\"results\":[";
        const bool pinFailed = wantPin && !pinned;
        for (int id = 0; id < kCpuSuiteWorkloadCount; ++id) {
            if (id) json << ",";
            const int base = id * 1000;
            const bool hasCooldown = id < kCpuSuiteWorkloadCount - 1 && cooldown > 0;
            const int span = hasCooldown ? 900 : 1000;
            const int warmSpan = (warmup * span) / std::max(1, warmup + duration);
            PortableLane lane;
            if (pinFailed) lane.error = "exclusive_affinity_not_obtained";
            else if (!allOk || cancelled) lane.error = cancelled ? "cancelled" : "not_run_after_lane_failure";
            else {
                lane = portable_single_core_lane(
                    id, wantPin ? targetCpu : -1, warmup, duration, &g_cancelSingleCoreSuite,
                    [&](double f) {
                        g_singleCoreSuiteProgressPermille.store(base + static_cast<int>(warmSpan * f),
                                                                std::memory_order_release);
                    },
                    [&](double f) {
                        g_singleCoreSuiteProgressPermille.store(base + warmSpan + static_cast<int>((span - warmSpan) * f),
                                                                std::memory_order_release);
                    });
                if (lane.cancelled) cancelled = true;
            }
            if (!lane.ok) allOk = false;
            json << "{\"workloadId\":" << id;
            append_portable_lane(json, lane, wantPin);
            json << "}";
            if (lane.ok && hasCooldown) {
                const auto cooldownStart = Clock::now();
                const auto cooldownEnd = cooldownStart + std::chrono::milliseconds(cooldown);
                while (Clock::now() < cooldownEnd) {
                    if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) { cancelled = true; break; }
                    const double f = std::chrono::duration<double, std::milli>(Clock::now() - cooldownStart).count() / cooldown;
                    g_singleCoreSuiteProgressPermille.store(base + 900 + static_cast<int>(100.0 * std::clamp(f, 0.0, 1.0)),
                                                            std::memory_order_release);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
            if (lane.ok && !cancelled) g_singleCoreSuiteProgressPermille.store(base + 1000, std::memory_order_release);
        }
        json << "],\"cancelled\":" << (cancelled ? "true" : "false")
             << ",\"ok\":" << (allOk && !cancelled ? "true" : "false") << "}";
    });
    return json.str();
}

static std::string impl_profileCore(int cpu, int warmupMs, int sampleMs, int repetitions) {
    if (!plat_affinity_supported()) return "{\"ok\":false,\"error\":\"affinity_unsupported_on_platform\"}";
    const LogicalCpu* target = find_cpu(cpu);
    if (!target) return "{\"ok\":false,\"error\":\"invalid_target_cpu\"}";
    const int warmup = std::max(20, std::min(250, warmupMs));
    const int sample = std::max(50, std::min(1000, sampleMs));
    const int reps = std::max(1, std::min(7, repetitions));
    bool pinned = false;
    double rates[3] = {0, 0, 0};
    int cpuStart = -1, cpuEnd = -1;
    on_benchmark_thread(cpu, pinned, [&]() {
        if (!pinned) return;
        cpuStart = plat_current_cpu(cpu_list());
        const int ids[3] = {0, 2, 3};
        for (int k = 0; k < 3; ++k) {
            CoreProfileWorkload w(ids[k], static_cast<uint64_t>(cpu + 1 + k * 31));
            (void)w.runUntil(Clock::now() + std::chrono::milliseconds(warmup));
            std::vector<double> samples;
            for (int r = 0; r < reps; ++r) {
                const auto start = Clock::now();
                const uint64_t units = w.runUntil(start + std::chrono::milliseconds(sample));
                const double s = std::chrono::duration<double>(Clock::now() - start).count();
                if (s > 0.0) samples.push_back(static_cast<double>(units) / s);
            }
            std::sort(samples.begin(), samples.end());
            rates[k] = samples.empty() ? 0.0 : samples[samples.size() / 2];
            publish_sink(w.sink());
        }
        cpuEnd = plat_current_cpu(cpu_list());
    });
    const bool ok = pinned && cpuStart == cpu && cpuEnd == cpu;
    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << (ok ? "true" : "false")
         << ",\"affinityApplied\":" << (pinned ? "true" : "false")
         << ",\"affinityRestored\":true"
         << ",\"executionCpuStart\":" << cpuStart
         << ",\"executionCpuEnd\":" << cpuEnd
         << ",\"samplesPerWorkload\":" << reps
         << ",\"throughputCompiler\":" << rates[0]
         << ",\"throughputAes\":" << rates[1]
         << ",\"throughputSgemm\":" << rates[2]
         << ",\"cpuBusyPercent\":100"
         << ",\"error\":\"" << (ok ? "" : "pin_failed") << "\"}";
    return json.str();
}

static std::string impl_profileAllPossibleCores(int warmupMs, int sampleMs, int repetitions, int) {
    if (!plat_affinity_supported())
        return "{\"ok\":false,\"error\":\"affinity_unsupported_on_platform\",\"profiles\":[]}";
    std::ostringstream json;
    json << "{\"ok\":true,\"possibleCpuCount\":" << cpu_list().size() << ",\"profiles\":[";
    size_t profiled = 0;
    for (size_t i = 0; i < cpu_list().size(); ++i) {
        const int id = cpu_list()[i].id;
        std::string one = impl_profileCore(id, warmupMs, sampleMs, repetitions);
        if (one.find("\"ok\":true") != std::string::npos) ++profiled;
        if (i) json << ",";
        json << "{\"id\":" << id << "," << one.substr(1);
    }
    json << "],\"profiledCount\":" << profiled << "}";
    return json.str();
}

static std::string impl_runMemoryWorkload(int kernel, int requestedThreads, int durationMs, int targetCpu,
                                          long long requestedBytes, bool perThreadArrays) {
    const auto& cpus = cpu_list();
    if (memory_bytes_per_element(kernel) == 0) return "{\"ok\":false,\"error\":\"invalid_kernel\"}";
    if (single_target_invalid(targetCpu)) return "{\"ok\":false,\"error\":\"target_cpu_restricted\"}";
    const int threadCount = targetCpu >= 0 ? 1
        : std::max(1, std::min(requestedThreads, static_cast<int>(cpus.size())));
    const uint64_t arrayBytes = clamp_memory_array_bytes(requestedBytes > 0 ? static_cast<uint64_t>(requestedBytes) : 0ULL);
    const size_t elements = static_cast<size_t>(arrayBytes / sizeof(float));
    const uint64_t setBytes = arrayBytes * 3ULL;
    if (!perThreadArrays && elements < static_cast<size_t>(threadCount) * 64ULL)
        return "{\"ok\":false,\"error\":\"invalid_working_set\"}";

    // Shared mode (large-array STREAM): one set of arrays split between the
    // workers. Per-thread mode (cache sweep): every worker owns a private set
    // of arrays of the requested size.
    float* shared = nullptr;
    if (!perThreadArrays) {
        shared = static_cast<float*>(plat_aligned_alloc(static_cast<size_t>(setBytes)));
        if (!shared) return "{\"ok\":false,\"error\":\"allocation_failed\"}";
        init_memory_arrays(shared, shared + elements, shared + 2 * elements, elements);
        execute_memory_kernel(kernel, shared, shared + elements, shared + 2 * elements, 0, elements);
    }

    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::atomic<int> pinOk{1};
    std::atomic<bool> allocationFailed{false};
    std::atomic<uint64_t> totalLogical{0};
    std::vector<int> observed(static_cast<size_t>(threadCount), -1), observedEnd(static_cast<size_t>(threadCount), -1);
    std::vector<Clock::time_point> starts(static_cast<size_t>(threadCount)), ends(static_cast<size_t>(threadCount));
    std::vector<std::thread> workers;
    Clock::time_point benchmarkEnd;
    for (int worker = 0; worker < threadCount; ++worker) {
        const int cpuId = targetCpu >= 0 ? targetCpu : cpus[static_cast<size_t>(worker)].id;
        workers.emplace_back([&, worker, cpuId]() {
            const size_t slot = static_cast<size_t>(worker);
            plat_prepare_benchmark_thread();
            if (plat_affinity_supported()) {
                const LogicalCpu* cpu = find_cpu(cpuId);
                if (!cpu || !plat_pin(*cpu)) pinOk.store(0, std::memory_order_relaxed);
            }
            float* local = nullptr;
            float* a = shared;
            size_t begin = 0, finish = elements;
            if (perThreadArrays) {
                // First touch on the worker's own CPU.
                local = static_cast<float*>(plat_aligned_alloc(static_cast<size_t>(setBytes)));
                if (!local) allocationFailed.store(true, std::memory_order_release);
                else {
                    init_memory_arrays(local, local + elements, local + 2 * elements, elements);
                    execute_memory_kernel(kernel, local, local + elements, local + 2 * elements, 0, elements);
                }
                a = local;
            } else {
                memory_worker_range(elements, threadCount, worker, begin, finish);
            }
            observed[slot] = plat_current_cpu(cpus);
            ready.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            starts[slot] = Clock::now();
            if (a && !allocationFailed.load(std::memory_order_acquire))
                totalLogical.fetch_add(stream_until(kernel, a, a + elements, a + 2 * elements, begin, finish, benchmarkEnd),
                                       std::memory_order_relaxed);
            observedEnd[slot] = plat_current_cpu(cpus);
            ends[slot] = Clock::now();
            if (local) plat_aligned_free(local);
        });
    }
    while (ready.load(std::memory_order_acquire) < threadCount) std::this_thread::yield();
    benchmarkEnd = Clock::now() + std::chrono::milliseconds(std::max(kMinMemoryDurationMs, durationMs));
    go.store(true, std::memory_order_release);
    for (auto& w : workers) w.join();
    if (shared) plat_aligned_free(shared);
    if (allocationFailed.load()) return "{\"ok\":false,\"error\":\"allocation_failed\"}";

    auto firstStart = starts.front();
    auto lastEnd = ends.front();
    for (int w = 1; w < threadCount; ++w) {
        firstStart = std::min(firstStart, starts[static_cast<size_t>(w)]);
        lastEnd = std::max(lastEnd, ends[static_cast<size_t>(w)]);
    }
    const double elapsed = std::chrono::duration<double>(lastEnd - firstStart).count();
    const uint64_t logical = totalLogical.load();
    const uint64_t workingSet = setBytes * (perThreadArrays ? static_cast<uint64_t>(threadCount) : 1ULL);
    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"kernel\":\"" << memory_kernel_name(kernel) << "\""
         << ",\"throughputBytesPerSec\":" << (elapsed > 0.0 ? static_cast<double>(logical) / elapsed : 0.0)
         << ",\"logicalBytes\":" << logical
         << ",\"elapsedSeconds\":" << elapsed
         << ",\"arrayBytes\":" << arrayBytes
         << ",\"totalWorkingSetBytes\":" << workingSet
         << ",\"perThreadArrays\":" << (perThreadArrays ? "true" : "false")
         << ",\"threadsUsed\":" << threadCount
         << ",\"coresExpected\":" << threadCount
         << ",\"affinityApplied\":" << (plat_affinity_supported() && pinOk.load() ? "true" : "false")
         << ",\"placement\":\"" << placement_mode() << "\""
         << ",\"executionCpu\":" << observed.front()
         << ",\"executionCpus\":";
    append_list(json, observed);
    json << ",\"executionCpusEnd\":";
    append_list(json, observedEnd);
    json << ",\"unavailableCpus\":[],\"restrictedCpus\":[]}";
    return json.str();
}

static std::string impl_runLatencyPoint(int targetCpu, long long requestedBytes) {
    if (single_target_invalid(targetCpu)) return "{\"ok\":false,\"error\":\"target_cpu_restricted\"}";
    const uint64_t bytes = clamp_latency_bytes(requestedBytes > 0 ? static_cast<uint64_t>(requestedBytes) : 0ULL);
    const bool wantPin = plat_affinity_supported() && targetCpu >= 0;
    bool pinned = false;
    std::string result;
    on_benchmark_thread(targetCpu, pinned, [&]() {
        if (wantPin && !pinned) {
            result = "{\"ok\":false,\"error\":\"target_cpu_restricted\"}";
            return;
        }
        char* base = static_cast<char*>(plat_aligned_alloc(static_cast<size_t>(bytes)));
        uint32_t* order = static_cast<uint32_t*>(
            plat_aligned_alloc(static_cast<size_t>(bytes / kLatencyLineBytes) * sizeof(uint32_t)));
        if (!base || !order) {
            if (base) plat_aligned_free(base);
            if (order) plat_aligned_free(order);
            result = "{\"ok\":false,\"error\":\"allocation_failed\"}";
            return;
        }
        build_latency_chain(base, bytes, order);
        plat_aligned_free(order);
        const LogicalCpu* target = wantPin ? find_cpu(targetCpu) : nullptr;
        const LatencyMeasurement m = measure_latency_chain(base, bytes,
            [&]() { return !wantPin || on_cpu(targetCpu); },
            [&]() { return target && plat_pin(*target); });
        plat_aligned_free(base);
        const int cpu = wantPin ? targetCpu : plat_current_cpu(cpu_list());
        result = m.ok ? latency_result_json(m, bytes, cpu, wantPin, false, placement_mode())
                      : "{\"ok\":false,\"error\":\"placement_unstable\"}";
    });
    return result;
}
